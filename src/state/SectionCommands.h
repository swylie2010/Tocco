/**
 * SectionCommands -- F59 stage 2: the two section edits that reshape the song
 * around a section instead of laying it over what is there.
 *
 * HOW IT FITS: built on state/SectionEdits.h (the rules) and the ordinary
 * commands in CommandVocabulary.h (Split, DuplicateSection). The GUI section
 * menu (MainComponent::runSectionEdit) and the agent tools reorder_section /
 * duplicate_section construct these; UndoStack runs them like any command, so
 * the edit lock and Undo apply unchanged.
 */
#pragma once

#include <state/CommandVocabulary.h>
#include <state/SectionEdits.h>

namespace MusiqueBox {

/**
 * F59 s2: moves a whole section to just before another section (or to the end
 * when `beforeSectionId` is empty). The pieces between trade places, so nothing
 * lands on top of anything: a rotation of [earlier start, later end). Regions,
 * notes, controllers, automation, markers, tempo and signature events travel
 * with the piece they start in (state/SectionEdits.h has the rules).
 */
class ReorderSectionCommand : public DescriptiveCommand {
public:
    ReorderSectionCommand(std::string sectionId, std::string beforeSectionId, CrossingPolicy policy)
        : mId(std::move(sectionId)), mBeforeId(std::move(beforeSectionId)), mPolicy(policy) {}

    bool execute(ProjectState& project) override {
        double a = 0.0, m = 0.0, b = 0.0;
        if (!rotationFor(project, a, m, b)) return false;
        ProjectState candidate = project;
        if (!prepareSectionBoundaries(candidate, {a, m, b}, mPolicy, "Move Section", splitRegionForSectionEdit, mErrorMsg))
            return false;
        rotateSectionRange(candidate, a, m, b);
        if (!canonicalizeArrangementState(candidate, mErrorMsg)) return false;
        mBefore = std::move(project);
        project = std::move(candidate);
        return true;
    }
    bool undo(ProjectState& project) override { project = mBefore; return true; }
    std::string getName() const override { return "Move Section"; }

private:
    bool fail(std::string message) { mErrorMsg = std::move(message); return false; }

    /** The rotation comes from SectionEdits.h, the same function the previews use. */
    bool rotationFor(const ProjectState& project, double& a, double& m, double& b) {
        return reorderRotation(project, mId, mBeforeId, a, m, b, mErrorMsg);
    }
    std::string mId, mBeforeId;
    CrossingPolicy mPolicy;
    ProjectState mBefore;
};

/**
 * F59 s2: "Duplicate Section" as a person means it -- the copy is inserted right
 * after the original and everything later moves later by the section's length.
 * The copy's regions are new regions (own ids) playing the same media files.
 * (DuplicateSectionCommand, which lays a copy over whatever is at a given beat,
 * stays for agents that ask for that.)
 */
class InsertSectionCopyCommand : public DescriptiveCommand {
public:
    InsertSectionCopyCommand(std::string sectionId, CrossingPolicy policy) : mId(std::move(sectionId)), mPolicy(policy) {}

    bool execute(ProjectState& project) override {
        const auto* found = findArrangementSection(project, mId);
        if (!found) { mErrorMsg = "Duplicate Section refused: section '" + mId + "' does not exist."; return false; }
        const double start = found->startBeat, length = found->lengthBeats, end = start + length;
        ProjectState candidate = project;
        if (!prepareSectionBoundaries(candidate, {start, end}, mPolicy, "Duplicate Section", splitRegionForSectionEdit, mErrorMsg))
            return false;
        insertSongSpace(candidate, end, length);
        DuplicateSectionCommand copy(mId, end); // the space at `end` is empty now
        if (!copy.execute(candidate)) { mErrorMsg = copy.getErrorMessage(); return false; }
        mCreatedId = copy.getCreatedId();
        mBefore = std::move(project);
        project = std::move(candidate);
        return true;
    }
    bool undo(ProjectState& project) override { project = mBefore; return true; }
    std::string getName() const override { return "Duplicate Section"; }
    std::string getCreatedId() const override { return mCreatedId; }

private:
    std::string mId, mCreatedId;
    CrossingPolicy mPolicy;
    ProjectState mBefore;
};

} // namespace MusiqueBox
