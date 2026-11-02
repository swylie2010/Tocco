/** F78 data-only lessons and local, opt-in summary history. All calls are message/worker thread only. */
#pragma once
#include <state/Command.h>
#include <practice/PracticeFeedback.h>
#include <juce_core/juce_core.h>
namespace MusiqueBox {
/** Validated content, retaining the author's explanation and explicit expected notes. */
struct Lesson { juce::var data; std::vector<MidiNote> notes; };
/** Shipped data directory; tests/authors can pass their own directory to catalogue/load. */
juce::File lessonDirectory();
/** Read a bounded catalogue. Invalid/incomplete lessons are named in errors. */
juce::var lessonCatalogue(const juce::File& directory = lessonDirectory());
/** Validate one portable lesson ID and its complete versioned data before use. */
bool loadLesson(const juce::String& id, Lesson& lesson, std::string& error,
                const juce::File& directory = lessonDirectory());
/** Compare explicit captured events at a declared practice tempo. Never stores audio. */
juce::var assessLesson(const Lesson&, const PracticeCapture&, double bpm, const PracticeSettings& = {});
/** Worker-only bounded mono file assessment; source is read, never copied or retained. */
juce::var assessLessonAudio(const Lesson&, const juce::File&, double bpm, const PracticeSettings& = {},
    bool monophonicConfirmed = false, const std::function<bool()>& cancelled = {});
/** Read optional summaries; settings/version are never collapsed into an improvement score. */
juce::var lessonHistory();
/** Atomic opt-in summary append or explicit delete. No project mutation/Undo; local preference data. */
juce::var changeLessonHistory(const juce::var& summary, bool erase);
/** Local opt-in history action; does not dirty musical state and is explicitly not undoable. */
class PracticeHistoryCommand : public DescriptiveCommand {
public:
    PracticeHistoryCommand(juce::var summary, bool erase) : summary_(summary), erase_(erase) {}
    bool execute(ProjectState&) override;
    bool undo(ProjectState&) override { return false; }
    bool affectsMidiNotes() const override { return false; }
    bool affectsTracks() const override { return false; }
    std::string getName() const override { return erase_ ? "Delete Practice History" : "Save Practice Summary"; }
    std::string getResultMessage() const override { return juce::JSON::toString(result_).toStdString(); }
private:
    juce::var summary_, result_; bool erase_;
};
/** Import as a new editable track into the current song; one Undo removes only that track. */
class OpenLessonCommand : public DescriptiveCommand {
public:
    explicit OpenLessonCommand(Lesson lesson) : lesson_(std::move(lesson)) {}
    bool execute(ProjectState&) override;
    bool undo(ProjectState&) override;
    std::string getName() const override { return "Open Lesson Material"; }
    std::string getCreatedId() const override { return id_; }
private:
    Lesson lesson_; std::string id_; Track track_;
};
}
