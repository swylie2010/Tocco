/** F78 accessible lesson reader and shared command controls. No automatic capture. */
#pragma once
#include <juce_gui_extra/juce_gui_extra.h>
#include <practice/LessonService.h>
#include <engine/AudioEngine.h>
#include <map>
namespace MusiqueBox {
class LessonPanel : public juce::Component, private juce::Timer {
public:
    using Execute = std::function<bool(std::unique_ptr<Command>, std::string*)>;
    LessonPanel(ProjectState&, AudioEngine&, Execute, juce::File directory = lessonDirectory());
    ~LessonPanel() override;
    void resized() override;
    void paint(juce::Graphics&) override;
private:
    friend struct LessonPanelTestAccess;
    std::shared_ptr<int> aliveToken{std::make_shared<int>(0)};
    ProjectState& project; AudioEngine& engine; Execute execute;
    juce::File directory; std::map<std::string,std::string> demos; uint64_t generation{0};
    Lesson lesson; juce::var catalogue, result; std::string demoId, songId; int refreshTick{0};
    juce::ComboBox lessons, regions;
    juce::TextEditor text, bpm, compensation;
    juce::Label active, status;
    juce::TextButton open{"Add editable lesson track"}, play{"Play / pause"}, repeat{"Repeat passage"}, slow{"Apply tempo"}, mute{"Mute / unmute demo"}, assess{"Assess chosen MIDI region"}, save{"Save this attempt locally"}, reset{"Delete local history"}, history{"Show history"};
    std::unique_ptr<juce::FileChooser> chooser;
    juce::TextButton audio{"Assess mono audio file"};
    juce::ToggleButton monophonic{"Audio contains isolated single notes with rests, no chords"};
    void chooseAudio(); void saveHistory(bool erase);
    void addDemo(); void togglePlay(); void muteDemo(); void updateActions(); void invalidateAttempt();
    bool currentRequest(uint64_t, const std::string&, const juce::String&, int) const;
    void queueAudio(const juce::File&, uint64_t);
    const Track* currentDemo() const;
    void chooseLesson(); void refreshRegions(); void assessRegion(); void timerCallback() override;
};
}

