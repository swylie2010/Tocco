/** F78 lesson content/service regressions. Reads small JSON files and writes isolated
 * temporary lesson/history data; no MainComponent, engine, recording or audio rendering.
 * Expected incremental suite cost under one second. */
#include <catch2/catch_test_macros.hpp>
#include <practice/LessonService.h>
#include <common/AppPaths.h>
#include <limits>
using namespace MusiqueBox;
namespace {
/** Load shipped content through the actual validator. */
Lesson shipped(const char* id = "piano-01") {
    Lesson lesson; std::string error;
    REQUIRE(loadLesson(id, lesson, error));
    return lesson;
}
/** Unique directory for incomplete-install fixtures; never touches user content. */
juce::File fixtureDirectory() {
    auto folder = juce::File::getCurrentWorkingDirectory().getChildFile("tests/temp")
        .getChildFile("f78-content-" + juce::Uuid().toString());
    REQUIRE(folder.createDirectory().wasOk()); return folder;
}
/** Copy author data so malformed fixture edits cannot change the shipped lesson. */
juce::var copy(const juce::var& value) { return juce::JSON::parse(juce::JSON::toString(value)); }
}
TEST_CASE("F78 all sixteen original lessons load with explicit events and rights", "[f78][lessons]") {
    const auto catalogue = lessonCatalogue();
    REQUIRE(catalogue["status"].toString() == "ok");
    REQUIRE(catalogue["errors"].size() == 0);
    REQUIRE(catalogue["lessons"].size() == 16);
    REQUIRE(catalogue["lessons"][0]["id"].toString() == "piano-01");
    REQUIRE(catalogue["lessons"][15]["id"].toString() == "guitar-08");
    for (const auto* instrument : {"piano", "guitar"}) for (int i = 1; i <= 8; ++i) {
        auto id = juce::String(instrument) + "-" + juce::String(i).paddedLeft('0', 2);
        Lesson lesson; std::string error; REQUIRE(loadLesson(id, lesson, error));
        REQUIRE(lesson.data["license"].toString() == "CC0-1.0");
        REQUIRE(lesson.data["chord_reference"].toString().isNotEmpty());
        REQUIRE_FALSE(lesson.notes.empty());
        REQUIRE(lesson.data["media"].size() == 0);
    }
}
TEST_CASE("F78 editable material preserves song and undo redo preserves lesson track identity", "[f78][lessons]") {
    ProjectState project; Track existing; existing.id = "existing"; existing.name = "Keep me";
    project.tracks.push_back(existing); const auto lesson = shipped(); OpenLessonCommand command(lesson);
    REQUIRE(command.execute(project)); const auto id = command.getCreatedId();
    const auto regionId = project.tracks.back().regions.front().id;
    REQUIRE(project.tracks.size() == 2); REQUIRE(project.tracks.back().regions.front().midiNotes.size() == 4);
    REQUIRE(project.tracks.back().regions.front().midiNotes.front().pitch == 60);
    REQUIRE(command.undo(project)); REQUIRE(project.tracks.size() == 1);
    REQUIRE(project.tracks.front().name == "Keep me");
    REQUIRE(command.execute(project)); REQUIRE(command.getCreatedId() == id);
    REQUIRE(project.tracks.back().regions.front().id == regionId);
    REQUIRE(project.tracks.size() == 2);
    const auto noteId = project.tracks.back().regions.front().midiNotes.front().id;
    OpenLessonCommand another(lesson); REQUIRE(another.execute(project));
    REQUIRE(project.tracks.back().regions.front().midiNotes.front().id != noteId);
}
TEST_CASE("F78 malformed interrupted missing and external media admission preserves prior lesson", "[f78][lessons]") {
    auto folder = fixtureDirectory(); auto lesson = shipped(); const auto before = juce::JSON::toString(lesson.data);
    std::string error;
    REQUIRE_FALSE(loadLesson("missing", lesson, error, folder)); REQUIRE(error.find("missing") != std::string::npos);
    REQUIRE(folder.getChildFile("piano-01.json").replaceWithText("{\"schema_version\":"));
    REQUIRE_FALSE(loadLesson("piano-01", lesson, error, folder)); REQUIRE(error == "Malformed lesson JSON");
    REQUIRE(juce::JSON::toString(lesson.data) == before);
    auto invalid = copy(lesson.data); juce::Array<juce::var> media; media.add("missing.wav");
    invalid.getDynamicObject()->setProperty("media", media);
    REQUIRE(folder.getChildFile("piano-01.json").replaceWithText(juce::JSON::toString(invalid)));
    REQUIRE_FALSE(loadLesson("piano-01", lesson, error, folder)); REQUIRE(error.find("media") != std::string::npos);
    REQUIRE(juce::JSON::toString(lesson.data) == before);
    REQUIRE_FALSE(loadLesson("../piano-01", lesson, error, folder)); REQUIRE(error == "Invalid lesson ID");
}
TEST_CASE("F78 lesson feedback distinguishes input refusals from poor performance", "[f78][lessons]") {
    const auto lesson = shipped(); PracticeCapture capture;
    capture.signalPresent = false; auto result = assessLesson(lesson, capture, 60);
    REQUIRE(result["status"].toString() == "not_assessed"); REQUIRE((int)result["missed"] == 0);
    capture.signalPresent = true; capture.permissionGranted = false; result = assessLesson(lesson, capture, 60);
    REQUIRE(result["reason"].toString() == "Capture permission refused"); REQUIRE((int)result["missed"] == 0);
    capture.permissionGranted = true; capture.deviceAvailable = false; result = assessLesson(lesson, capture, 60);
    REQUIRE(result["reason"].toString() == "Input device unavailable"); REQUIRE((int)result["missed"] == 0);
    capture.deviceAvailable = true; result = assessLesson(shipped("guitar-06"), capture, 60);
    REQUIRE(result["status"].toString() == "not_assessed"); REQUIRE(result["reason"].toString().contains("Polyphonic"));
}
TEST_CASE("F78 course oracle middle C occurs at zero two four six seconds", "[f78][lessons]") {
    PracticeCapture capture; capture.events = {{60,0},{60,2},{60,4},{60,6}};
    auto result = assessLesson(shipped(), capture, 60);
    REQUIRE((int)result["matched"] == 4); REQUIRE((int)result["missed"] == 0);
    capture.events[1] = {61,2}; capture.events[3] = {60,6.2}; result = assessLesson(shipped(), capture, 60);
    REQUIRE((int)result["matched"] == 2); REQUIRE((int)result["late"] == 1);
    REQUIRE((int)result["missed"] == 1); REQUIRE((int)result["extra"] == 1);
}
TEST_CASE("F78 tempo and event bounds refuse invalid assessment", "[f78][lessons]") {
    const auto lesson = shipped(); PracticeCapture capture;
    REQUIRE(assessLesson(lesson,capture,std::numeric_limits<double>::quiet_NaN())["status"].toString() == "error");
    REQUIRE(assessLesson(lesson,capture,29)["status"].toString() == "error");
    capture.events.resize(4097); auto result=assessLesson(lesson,capture,60);
    REQUIRE(result["status"].toString() == "not_assessed"); REQUIRE((int)result["missed"] == 0);
}
TEST_CASE("F78 optional history separates versions and settings without recording retention", "[f78][lessons]") {
    REQUIRE(hasToccoApplicationDataOverride());
    const auto saved = lessonHistory(); REQUIRE(saved.isArray());
    const auto file = toccoApplicationDataDirectory().getChildFile("practice-history.json");
    struct Restore { juce::File file; juce::var saved; ~Restore() { file.replaceWithText(juce::JSON::toString(saved)); } } restore{file,saved};
    changeLessonHistory({},true); REQUIRE(lessonHistory().size() == 0);
    auto lesson=shipped(); PracticeCapture capture; capture.events={{60,0},{60,2},{60,4},{60,6}};
    auto summary=assessLesson(lesson,capture,60); summary.getDynamicObject()->setProperty("recording", "private PCM must not persist");
    REQUIRE(changeLessonHistory(summary,false).isArray());
    lesson.data=copy(lesson.data); lesson.data.getDynamicObject()->setProperty("version",2);
    PracticeSettings settings; settings.timingToleranceSeconds=.1;
    REQUIRE(changeLessonHistory(assessLesson(lesson,capture,90,settings),false).isArray());
    const auto history=lessonHistory(); REQUIRE(history.size()==2);
    REQUIRE((int)history[0]["version"]==1); REQUIRE((int)history[1]["version"]==2);
    REQUIRE((double)history[0]["tempo_bpm"]==60); REQUIRE((double)history[1]["tempo_bpm"]==90);
    REQUIRE((double)history[1]["timing_tolerance_seconds"]==.1);
    REQUIRE_FALSE(file.loadFileAsString().contains("private PCM"));
    changeLessonHistory({},true); REQUIRE_FALSE(file.existsAsFile());
}
