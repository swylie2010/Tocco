/** F78 panel lifecycle regressions. Heap AudioEngine via shared fixture; small JSON
 * copies only, no MainComponent, device, recording, render or asynchronous wait.
 * Expected suite increment below 5 seconds; qualification records actual duration. */
#include <catch2/catch_test_macros.hpp>
#include <ui/LessonPanel.h>
#include "TestFixtures.h"
namespace MusiqueBox {
/** Narrow test access exercises the same callbacks/helpers as the visible controls. */
struct LessonPanelTestAccess {
    static void choose(LessonPanel& p,int index) { p.lessons.setSelectedItemIndex(index,juce::sendNotificationSync); }
    static void add(LessonPanel& p) { p.addDemo(); }
    static std::string demo(const LessonPanel& p) { return p.demoId; }
    static bool valid(const LessonPanel& p) { return !p.lesson.notes.empty(); }
    static bool playEnabled(const LessonPanel& p) { return p.play.isEnabled(); }
    static bool openEnabled(const LessonPanel& p) { return p.open.isEnabled(); }
    static juce::String explanation(const LessonPanel& p) { return p.text.getText(); }
    static uint64_t generation(const LessonPanel& p) { return p.generation; }
    static bool accepts(const LessonPanel& p,uint64_t n,const std::string& song) { return p.currentRequest(n,song,p.lesson.data["id"].toString(),(int)p.lesson.data["version"]); }
    static void invalidate(LessonPanel& p) { p.invalidateAttempt(); }
    static void tick(LessonPanel& p) { p.timerCallback(); }
};
}
using namespace MusiqueBox;
namespace {
/** Copy two real lessons to a disposable catalogue, then mutate only those copies. */
juce::File panelContent() {
    auto folder=juce::File::getCurrentWorkingDirectory().getChildFile("tests/temp").getChildFile("f78-panel-"+juce::Uuid().toString());
    REQUIRE(folder.createDirectory().wasOk());
    for(auto name:{"piano-01.json","piano-02.json"}) REQUIRE(lessonDirectory().getChildFile(name).copyFileTo(folder.getChildFile(name)));
    return folder;
}
/** Real commands mutate fixture state; no alternate implementation of the actions. */
LessonPanel::Execute executor(ProjectState& state) {
    return [&state](std::unique_ptr<Command> command,std::string* id) {
        const bool ok=command->execute(state); if(ok && id) *id=command->getCreatedId(); return ok;
    };
}
bool muted(const ProjectState& state,const std::string& id) {
    for(const auto& track:state.tracks) if(track.id==id) return track.isMuted;
    FAIL("Expected owned demonstration missing"); return false;
}
}
TEST_CASE("F78 panel switches and repeated imports silence only owned demos", "[f78][panel]") {
    auto engine=TestFixtures::makeEngine(); ProjectState state; state.projectId="panel-song";
    Track untouched; untouched.id="untouched"; state.tracks.push_back(untouched);
    LessonPanel panel(state,*engine,executor(state),panelContent());
    REQUIRE_FALSE(LessonPanelTestAccess::playEnabled(panel));
    LessonPanelTestAccess::add(panel); const auto first=LessonPanelTestAccess::demo(panel);
    REQUIRE(LessonPanelTestAccess::playEnabled(panel)); REQUIRE_FALSE(muted(state,first));
    LessonPanelTestAccess::choose(panel,1); REQUIRE(muted(state,first));
    REQUIRE_FALSE(LessonPanelTestAccess::playEnabled(panel)); REQUIRE_FALSE(muted(state,"untouched"));
    LessonPanelTestAccess::add(panel); const auto second=LessonPanelTestAccess::demo(panel);
    LessonPanelTestAccess::choose(panel,0); REQUIRE(muted(state,second));
    REQUIRE(LessonPanelTestAccess::demo(panel)==first);
    LessonPanelTestAccess::add(panel); REQUIRE(LessonPanelTestAccess::demo(panel)!=first);
    REQUIRE(muted(state,first)); REQUIRE_FALSE(muted(state,"untouched"));
}
TEST_CASE("F78 failed selected content invalidates previous lesson and actions", "[f78][panel]") {
    auto engine=TestFixtures::makeEngine(); ProjectState state; const auto folder=panelContent();
    REQUIRE(folder.getChildFile("piano-02.json").replaceWithText("{"));
    {
        LessonPanel partial(state,*engine,executor(state),folder);
        REQUIRE(LessonPanelTestAccess::valid(partial));
        REQUIRE(LessonPanelTestAccess::explanation(partial).contains("piano-02.json: Malformed lesson JSON"));
    }
    REQUIRE(lessonDirectory().getChildFile("piano-02.json").copyFileTo(folder.getChildFile("piano-02.json")));
    LessonPanel panel(state,*engine,executor(state),folder); LessonPanelTestAccess::add(panel);
    for(const auto& file:folder.findChildFiles(juce::File::findFiles,false,"*.json")) REQUIRE(file.replaceWithText("{"));
    LessonPanelTestAccess::choose(panel,1);
    REQUIRE_FALSE(LessonPanelTestAccess::valid(panel)); REQUIRE_FALSE(LessonPanelTestAccess::openEnabled(panel));
    REQUIRE_FALSE(LessonPanelTestAccess::playEnabled(panel));
    const auto tracks=state.tracks.size(); LessonPanelTestAccess::add(panel); REQUIRE(state.tracks.size()==tracks);
}
TEST_CASE("F78 request generation rejects superseded same-lesson and song callbacks", "[f78][panel]") {
    auto engine=TestFixtures::makeEngine(); ProjectState state; state.projectId="first-song";
    LessonPanel panel(state,*engine,executor(state),panelContent());
    const auto request=LessonPanelTestAccess::generation(panel);
    REQUIRE(LessonPanelTestAccess::accepts(panel,request,"first-song"));
    LessonPanelTestAccess::invalidate(panel);
    REQUIRE_FALSE(LessonPanelTestAccess::accepts(panel,request,"first-song"));
    const auto next=LessonPanelTestAccess::generation(panel);
    LessonPanelTestAccess::choose(panel,1); LessonPanelTestAccess::choose(panel,0);
    REQUIRE_FALSE(LessonPanelTestAccess::accepts(panel,next,"first-song"));
    const auto latest=LessonPanelTestAccess::generation(panel); state.projectId="second-song";
    REQUIRE_FALSE(LessonPanelTestAccess::accepts(panel,latest,"first-song"));
    LessonPanelTestAccess::tick(panel); REQUIRE(LessonPanelTestAccess::generation(panel)>latest);
}
