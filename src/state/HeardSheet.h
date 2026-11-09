/**
 * HeardSheet.h -- the "What I heard" sheet (Hearing H3): what the song is about, its mood and where it turns,
 * each point tied to a moment in a recording, written by an AI and corrected by the person.
 *
 * WHY: Tocco never measures meaning (plan rule 1). On the first real song an AI's reading of the vocal was
 * invisible until Sowily listened. Written down here, it is the touchpoint: both see the same sheet, the person
 * corrects it, and the AI reads back exactly what the person changed. The person's word stands over the AI's,
 * so an AI may add points and change its own, but never a point the person wrote or changed ("AI may miss,
 * never damage").
 *
 * How the parts fit: both doors build one `EditHeardSheetCommand` (adds, changes, removals in one undoable
 * step). The AI's door is three MCP tools (read_heard_sheet, add_heard_points, change_heard_point); the
 * person's door is the What I Heard window (ui/HeardSheetWindow). `heardSheetText` is what both read back.
 * Checking a moment against the recording's length reads a file header, so it lives in the doors
 * (`heardMomentProblem`), never in the command.
 */
#pragma once
#include <state/CommandVocabulary.h>

#include <string>
#include <vector>

namespace MusiqueBox {

constexpr size_t kMaxHeardPoints = 500;          // a sheet, not a transcript
constexpr size_t kMaxHeardPointChars = 600;      // a few sentences per point
constexpr size_t kMaxHeardPointsPerEdit = 50;

enum class SheetDoor { Person, Ai };

/** A point to add. `kind` is one of heardKinds(). */
struct NewHeardPoint { std::string regionId; double atSeconds{0.0}; std::string kind, text; };
/** A change to an existing point: new text, or "" to remove it. */
struct HeardChange { std::string pointId, text; };

/** The four kinds, in the order the window offers them. */
const std::vector<std::string>& heardKinds();

/** "" when `text` may be a point's words; otherwise why not. */
std::string heardTextProblem(const std::string& text);

/** "" when `at` seconds is a real moment of recording `regionId` in `song`; otherwise why not. Reads a file header. */
std::string heardMomentProblem(const ProjectState& song, const std::string& regionId, double at);

/** Reads a moment a person typed: "1:23.4", "1:23" or "83.4" (seconds). False when it is none of those. */
bool parseHeardMoment(const std::string& typed, double& seconds);

/** The whole sheet as plain text, for the AI and for tests: every point, who wrote it, and what the person changed. */
std::string heardSheetText(const ProjectState& song);

class EditHeardSheetCommand : public DescriptiveCommand {
public:
    EditHeardSheetCommand(SheetDoor door, std::vector<NewHeardPoint> adds, std::vector<HeardChange> changes)
        : mDoor(door), mAdds(std::move(adds)), mChanges(std::move(changes)) {}
    std::string getName() const override { return "Edit What I Heard"; }
    std::string getResultMessage() const override { return mResult; }
    bool affectsMidiNotes() const override { return false; }
    bool affectsTracks() const override { return false; }
    bool execute(ProjectState& song) override;
    bool undo(ProjectState& song) override;   // puts the sheet back (the undo stack restores a whole-song copy anyway)

private:
    std::string problem(const ProjectState& song) const;
    std::string addProblem(const ProjectState& song, const NewHeardPoint& add) const;
    std::string changeProblem(const ProjectState& song, const HeardChange& change) const;
    void apply(ProjectState& song);

    SheetDoor mDoor;
    std::vector<NewHeardPoint> mAdds;
    std::vector<HeardChange> mChanges;
    std::vector<HeardPoint> mBefore;
    std::string mResult;
};

} // namespace MusiqueBox
