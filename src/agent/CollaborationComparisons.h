/**
 * F75 CollaborationComparisons: the question a person was asked about a set of heard
 * options, their exact answer, and any later clarification, saved with the song.
 *
 * How it fits: the rows live in the same project-embedded conversation history as
 * concerns and candidate decisions (CollaborationHistory), so they share its
 * transactional save, retention and paging. Keep/Reject/Defer stay on the candidate
 * rows; a comparison only LINKS to them. That separation is the point of F75: an
 * application action ("this option was not applied") is never rewritten into an
 * opinion ("the alternatives are poor"), and an answer to one question ("which would
 * you sing over today?") never becomes a lasting taste rule.
 *
 * Every function here runs on the message thread. Nothing is inferred from the
 * person's words: fields they did not state stay absent and read back as "not stated".
 */
#pragma once
#include <agent/CollaborationProposals.h>
#include <state/StateModels.h>
#include <juce_core/juce_core.h>
#include <string>
#include <vector>

namespace MusiqueBox {

/** Bounds; the history-wide 4 MiB bound still applies on top of these. */
constexpr int kMaxComparisons = 64;
constexpr int kMaxComparisonEntries = 16;   // responses, and separately clarifications, per comparison
constexpr int kMaxOfferedOptions = 8;

/**
 * Applies "ask", "respond" or "clarify" to the parsed history root.
 * Inputs: the history root (mutated), the live song, the action and its request data
 * (already stamped with "generation"). Output: false + error when refused; id = the
 * comparison touched. Side effects: none outside root.
 */
bool applyComparisonAction(juce::var& root, const ProjectState& project, const std::string& action,
    const juce::var& data, std::string& id, std::string& error);

/** Load-time check of the optional "comparisons" collection; absent is valid. */
bool validateComparisons(const juce::var& root, std::string& error);

/** Expire the oldest answered comparisons beyond kMaxComparisons; never an unanswered one. */
void retainComparisons(juce::var& root);

/**
 * Builds a complete "ask" request: the caller's question and option IDs plus the exact
 * WAV identities Tocco rendered for them (read from the preview jobs, never from the caller).
 * Inputs: request args (question, use_case, intention_id, proposal_ids, asked_by, started).
 * Output: data ready for CollaborationHistoryCommand("ask"), or error. Side effects: none.
 */
juce::var prepareComparisonAsk(const ProjectState& project, const JobQueue& queue,
    const juce::var& args, std::string& error);

/** The one plain-language scope description shared by the pane and the agent reply (Rule 21). */
std::vector<std::string> describeComparisonScope(const ProjectState& project, const juce::var& comparison);

/** The scope lines for one option before any question is asked (the pane shows them on selection). */
std::vector<std::string> describeOptionScope(const ProjectState& project, const JobQueue& queue, const std::string& proposalId);

/** What this comparison's answer means and does not mean, in one sentence. */
std::string comparisonMeaning(const juce::var& comparison);

/** Short summaries of the most recent comparisons for the focused handoff (bounded text). */
juce::Array<juce::var> comparisonHandoff(const juce::var& root, int count);

/**
 * The one entry point the pane and the agent tool share: validates the song identity,
 * resolves heard files for "ask", then runs CollaborationHistoryCommand. Output: the
 * comparison's id, its plain-language scope lines and meaning sentence. Side effects:
 * the conversation history changes (the caller marks the song unsaved); music is untouched.
 */
ProposalResult recordComparison(ProjectState& live, UndoStack& history, const JobQueue& queue, const juce::var& args);

/** The candidate IDs a comparison offered, used to link actions to questions. */
std::vector<std::string> comparisonsMentioning(const juce::var& root, const std::string& proposalId);

} // namespace MusiqueBox
