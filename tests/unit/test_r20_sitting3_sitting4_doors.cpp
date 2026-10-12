/*
==============================================================================
    test_r20_sitting3_sitting4_doors.cpp
    Milestone R20 Sittings 3–4 — The doors that were built one level up, and
    two editors joined to the program.

    Per Rule 27-A and the spec's proof clause, each door gets two assertions:

      1. the exact menu string is really in the File menu the program builds,
         and
      2. the menu item reaches MainComponent's callback -- proven by the
         command's observable effect where the door acts immediately, and by
         the wiring itself where the door opens a folder picker a headless test
         cannot answer.

    Both halves of (2) go red if the callback assignment in MainComponent.cpp is
    deleted, because the menu item then dispatches to an unset std::function and
    nothing happens at all. A test that only checked the string would be testing
    the string, not the door.

    One MainComponent, no SECTIONs: Catch2 re-runs a TEST_CASE body per section,
    and constructing one costs about four minutes in this build unless the audio
    callback is detached first (which is why every fast GUI test in this suite
    does that on the line after construction).
==============================================================================
*/

#include <catch2/catch_test_macros.hpp>
#include <state/StateModels.h>
#include <state/UndoStack.h>
#include <state/CommandVocabulary.h>
#include <engine/AudioEngine.h>
#include <ui/MainComponent.h>
#include <ui/AppMenuBarModel.h>
#include <string>
#include <type_traits>
#include <vector>
#include <chrono>
#include <thread>

#include "TestFixtures.h"

using namespace MusiqueBox;

namespace {

/** Every item text in the File menu, as the menu actually builds itself.
    Reading the built menu rather than grepping the source means a string that
    only exists in a comment, or in a menu that is never assembled, does not
    count. */
std::vector<std::string> fileMenuItemTexts(AppMenuBarModel& model, int menuIndex = 0) {
    juce::PopupMenu menu = model.getMenuForIndex(menuIndex, menuIndex == 0 ? "File" : "Edit");
    std::vector<std::string> texts;
    juce::PopupMenu::MenuItemIterator it(menu, true);
    while (it.next()) {
        texts.push_back(it.getItem().text.toStdString());
    }
    return texts;
}

bool menuHas(const std::vector<std::string>& texts, const std::string& wanted) {
    for (const auto& t : texts) {
        if (t == wanted) return true;
    }
    return false;
}

} // namespace

TEST_CASE("R20 Sitting 3 - the seven doors exist in the File menu", "[r20][sitting3]") {
    AppMenuBarModel::Callbacks none;
    AppMenuBarModel model(none);
    auto texts = fileMenuItemTexts(model);

    // Exactly the strings the spec's Reachability manifest names.
    REQUIRE(menuHas(texts, "Export Stems..."));
    REQUIRE(menuHas(texts, "Finish Song..."));
    REQUIRE(menuHas(texts, "Archive Project..."));
    REQUIRE(menuHas(texts, "Propose Arrangement"));
    REQUIRE(menuHas(texts, "Generate Variation"));
    REQUIRE(menuHas(texts, "Keep This Variation"));
    // Moved to the Edit menu 2026-09-13 at Sowily's direction ("Anything with the term Edit
    // in it ... would go under the Edit heading"). The door still exists -- in Edit, and
    // NOT left behind in File as a second copy.
    const auto editTexts = fileMenuItemTexts(model, 1);
    REQUIRE(menuHas(editTexts, "Pitch Editor..."));
    REQUIRE(menuHas(editTexts, "Timing Editor..."));
    REQUIRE_FALSE(menuHas(texts, "Pitch Editor..."));
    REQUIRE_FALSE(menuHas(texts, "Timing Editor..."));
}

TEST_CASE("R20 Sittings 3-4 - every door is wired, and the ones that act, act",
          "[r20][sitting3][sitting4][gui]") {
    ProjectState project;
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    UndoStack undoStack(50);
    auto mainCompOwner = TestFixtures::makeMainComponent(project, engine, undoStack);
    MainComponent& mainComp = *mainCompOwner;
    // Detach the audio callback immediately: leaving it attached makes this test
    // take four minutes, for reasons that predate R20.
    mainComp.getDeviceManager().removeAudioCallback(&mainComp);
    mainComp.setSize(1280, 720);

    // --- Every door reaches a callback. False if the assignment is deleted. ---
    REQUIRE(mainComp.menuActionIsWiredForTest(AppMenuBarModel::kFileExportStems));
    REQUIRE(mainComp.menuActionIsWiredForTest(AppMenuBarModel::kFileFinishSong));
    REQUIRE(mainComp.menuActionIsWiredForTest(AppMenuBarModel::kFileArchiveProject));
    REQUIRE(mainComp.menuActionIsWiredForTest(AppMenuBarModel::kFileProposeArrangement));
    REQUIRE(mainComp.menuActionIsWiredForTest(AppMenuBarModel::kFileGenerateVariation));
    REQUIRE(mainComp.menuActionIsWiredForTest(AppMenuBarModel::kFileKeepVariation));
    REQUIRE(mainComp.menuActionIsWiredForTest(AppMenuBarModel::kFilePitchEditor));

    // F43c removed the hardcoded genre ladder. With no Library Survey output
    // installed, the old door stays wired but refuses rather than inventing a
    // corpus profile.
    REQUIRE(project.tracks.empty());
    mainComp.invokeMenuActionForTest(0, AppMenuBarModel::kFileProposeArrangement);
    REQUIRE(project.tracks.empty());

    // --- Generate Variation offers one; Keep This Variation takes it. ---
    LastVariation::clear();
    project.serviceBudget = 10;
    project.bpm = 100.0;

    mainComp.invokeMenuActionForTest(0, AppMenuBarModel::kFileGenerateVariation);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while (!LastVariation::exists() && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    REQUIRE(LastVariation::exists());

    // A variation is an offer: generating one must not change the arrangement
    // underneath the person who asked to see it.
    REQUIRE(project.bpm == 100.0);

    double offeredBpm = LastVariation::get().variationProject.bpm;
    REQUIRE(offeredBpm != 100.0);

    mainComp.invokeMenuActionForTest(0, AppMenuBarModel::kFileKeepVariation);
    REQUIRE(project.bpm == offeredBpm);

    // And keeping it is one undo step, not a new project you cannot get out of.
    REQUIRE(undoStack.canUndo());
    REQUIRE(undoStack.undo(project));
    REQUIRE(project.bpm == 100.0);

    // --- The pitch editor is a thing a person can open. ---
    // Never constructed anywhere in src/ before R20 s4: it compiled, it was in
    // CMakeLists, and no route in the program reached it.
    REQUIRE(mainComp.getPitchEditorForTest() == nullptr);

    mainComp.invokeMenuActionForTest(0, AppMenuBarModel::kFilePitchEditor);

    auto* editor = mainComp.getPitchEditorForTest();
    REQUIRE(editor != nullptr);
    REQUIRE(editor->isVisible());

    // Installed open, not installed shut: a component with empty bounds is
    // invisible and unclickable and passes every other check this project owns.
    REQUIRE(editor->getWidth() > 0);
    REQUIRE(editor->getHeight() > 0);
}

TEST_CASE("R20 Sitting 4 - a pitch edit is one undo step on the real stack",
          "[r20][sitting4]") {
    ProjectState project;
    UndoStack undoStack(50);

    Track track;
    track.id = "t1";
    track.name = "Vocal";
    track.type = TrackType::Audio;

    Region region;
    region.id = "r1";
    region.type = RegionType::Audio;
    region.name = "Take One";
    region.startBeat = 0.0;
    region.lengthBeats = 4.0;

    Take take;
    take.takeId = "tk1";
    region.takes.push_back(take);
    region.activeTakeId = "tk1";
    track.regions.push_back(region);
    project.tracks.push_back(track);

    PitchEditorComponent editor(project, undoStack, nullptr);
    editor.setSize(800, 400);
    // The region has no audio file, so the analysis job is not started; this is
    // only telling the editor which take its edits belong to.
    editor.setRegion("t1", "r1");

    // Stands in for a drag: the editor's own profile is what a drag mutates, and
    // commitProfileEdit is what mouseUp calls once the gesture ends.
    REQUIRE(project.tracks[0].regions[0].takes[0].pitchProfileJson.empty());
    REQUIRE(editor.commitProfileEdit());

    // The edit landed on the take, through the real stack, as one undoable step,
    // and the project knows it is unsaved.
    REQUIRE(undoStack.canUndo());
    REQUIRE_FALSE(project.tracks[0].regions[0].takes[0].pitchProfileJson.empty());
    REQUIRE(undoStack.hasUnsavedChanges());

    REQUIRE(undoStack.undo(project));
    REQUIRE(project.tracks[0].regions[0].takes[0].pitchProfileJson.empty());
}

TEST_CASE("R20 Sitting 4 - a score view cannot be built without a real undo stack",
          "[r20][sitting4]") {
    // The two-argument constructor delegated with `*new UndoStack()`, so every
    // score edit was command-routed into a leaked stack nobody owned: the note
    // moved on screen, never reached the engine, and could not be undone. It is
    // deleted; this asserts the type no longer offers that way in.
    REQUIRE_FALSE((std::is_constructible<ScoreView, ProjectState&, std::function<void()>>::value));
    REQUIRE((std::is_constructible<ScoreView, ProjectState&, UndoStack&, std::function<void()>>::value));
}
