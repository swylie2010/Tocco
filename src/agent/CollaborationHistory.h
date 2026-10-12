/** Project-local, bounded musical continuity. Message-thread metadata commands;
 * no inference, file reads, or audio work occurs while reading this history. */
#pragma once
#include <state/Command.h>
#include <juce_core/juce_core.h>

namespace MusiqueBox {
juce::var collaborationHistory(const ProjectState& project);
bool validateCollaborationHistory(const std::string& json, std::string& error);
juce::var collaborationHandoff(const ProjectState& project);
juce::var collaborationHistoryPage(const ProjectState& project, const juce::var& args, std::string& error);
bool validateIntentionScope(const ProjectState& before, const ProjectState& after,
    const std::string& intentionId, double lo, double hi, bool expanded, std::string& error);
void preserveCollaborationHistory(const ProjectState& current, ProjectState& restored);

/** Shared GUI/MCP mutation: create/revise/archive/clear an intention, or record an
 * explicit candidate lifecycle event. Does not create a musical Undo step. */
class CollaborationHistoryCommand : public Command {
public:
    CollaborationHistoryCommand(std::string action, juce::var data);
    bool execute(ProjectState& project) override;
    bool undo(ProjectState&) override { return false; }
    std::string getName() const override { return "Musical conversation"; }
    std::string getErrorMessage() const override { return mError; }
    std::string getCreatedId() const override { return mId; }
    bool affectsMidiNotes() const override { return false; }
    bool affectsTracks() const override { return false; }
private:
    std::string mAction, mError, mId;
    juce::var mData;
};
} // namespace MusiqueBox
