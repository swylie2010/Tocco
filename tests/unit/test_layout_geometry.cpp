// Geometry plumbing for the M2.5 left-column re-architecture (Task 1).
//
// The arrange origin (where beat 0 maps to on screen) must equal the width of
// the left column. Before Task 1, TimelineTransform::timelineStartX was never
// assigned and defaulted to 280 while layout used a different left band, so
// beat 0 landed nowhere in particular. This locks the invariant.
#include <catch2/catch_test_macros.hpp>
#include <ui/MainComponent.h>
#include <ui/AppMenuBarModel.h>
#include <ui/LayoutMetrics.h>
#include <ui/TrackHeaderComponent.h>
#include <ui/MixerPanel.h>

#include "TestFixtures.h"

using namespace MusiqueBox;

// juce::Button::triggerClick() posts an async command message (handled off
// the native message pump) rather than invoking onClick synchronously, and
// this build has JUCE_MODAL_LOOPS_PERMITTED off (the app default), so there
// is no public API to spin that queue in a headless test. A real mouse click
// instead reaches Button::mouseDown()/mouseUp() directly and synchronously
// (see juce_Button.cpp) -- so this helper drives those, which is also a more
// faithful simulation of "a click landed on this control" than an async
// command message would be.
static void simulateClick(juce::Component& target) {
    auto mouseSource = juce::Desktop::getInstance().getMainMouseSource();
    auto centre = target.getLocalBounds().getCentre().toFloat();
    auto now = juce::Time::getCurrentTime();
    juce::MouseEvent down(mouseSource, centre, juce::ModifierKeys::leftButtonModifier,
                          1.0f, 0.0f, 0.0f, 0.0f, 0.0f, &target, &target, now, centre, now, 1, false);
    target.mouseDown(down);
    juce::MouseEvent up(mouseSource, centre, juce::ModifierKeys::noModifiers,
                        1.0f, 0.0f, 0.0f, 0.0f, 0.0f, &target, &target, now, centre, now, 1, false);
    target.mouseUp(up);
}

// A bare-bones MouseEvent at (x,y) with no modifiers/buttons -- mirrors the
// helper in test_gui_events.cpp (that copy is static/file-local, so the Task 5
// gesture tests carry their own). Drives MainComponent's mouse handlers with a
// synthetic position, which is all the arrange hit-tests read.
static juce::MouseEvent createMockMouseEvent(float x, float y, juce::Component* comp = nullptr) {
    auto source = juce::Desktop::getInstance().getMainMouseSource();
    return juce::MouseEvent(source,
                            juce::Point<float>(x, y),
                            juce::ModifierKeys(),
                            1.0f,
                            0.0f, 0.0f,
                            0.0f, 0.0f,
                            comp, comp,
                            juce::Time::getCurrentTime(),
                            juce::Point<float>(x, y),
                            juce::Time::getCurrentTime(),
                            1, false);
}

TEST_CASE("Arrange origin equals left column width", "[gui][layout]") {
    // Process-lifetime JUCE GUI active
    {
        ProjectState project;
        auto engineOwner = TestFixtures::makeEngine();
        AudioEngine& engine = *engineOwner;
        UndoStack undoStack(10);
        auto mainCompOwner = TestFixtures::makeMainComponent(project, engine, undoStack);
        MainComponent& mainComp = *mainCompOwner;
        mainComp.setSize(1280, 720);
        // Beat 0 must map to the left edge of the arrange area = 230px column.
        REQUIRE(mainComp.getBeatForX(Layout::kLeftColumnW) == 0.0);
    }
    // juce::shutdownJuce_GUI();
}

// Task 2 (M2.5): the track header tile owns its own hit-testing (rule G1).
// Before this, mute/solo/arm were painted pixels in MainComponent hit-tested
// by x-coordinate math -- the source of clicks landing on the wrong control.
// This proves the standalone tile's mute chip is a real juce::Button that
// fires the callback itself, with no coordinate math involved at all.
TEST_CASE("TrackHeaderComponent lays out chips and reports clicks", "[gui][layout]") {
    // juce::initialiseJuce_GUI();
    {
        TrackHeaderComponent tile;
        Track t; t.id = "trk1"; t.name = "Drums"; t.isMuted = false;
        tile.setTrack(t);
        tile.setBounds(0, 0, (int)Layout::kLeftColumnW, 45);
        bool muted = false;
        tile.onMuteToggled = [&]{ muted = true; };
        auto mb = tile.muteChipBounds();
        REQUIRE(mb.getWidth() > 0);
        // Simulate a real click on the mute chip itself -- the tile owns the
        // hit-test, not the parent: no coordinate math routes this, the click
        // lands directly on the child juce::Button returned by the accessor.
        simulateClick(tile.mMuteChipForTest());
        REQUIRE(muted == true);

        // T3.5: M/S/arm are three real chips, each 20x17 (README S4 spec,
        // design HTML cards 1a/1c line ~211 "width:20px;height:17px"). Not a
        // painted rectangle triple -- three separate juce::Buttons.
        REQUIRE(tile.muteChipBounds().getWidth() == 20);
        REQUIRE(tile.muteChipBounds().getHeight() == 17);
        REQUIRE(tile.soloChipBounds().getWidth() == 20);
        REQUIRE(tile.soloChipBounds().getHeight() == 17);
        REQUIRE(tile.armBounds().getWidth() == 20);
        REQUIRE(tile.armBounds().getHeight() == 17);

        // UX1: M/S/arm chips grow when tile height >= 60 -- to 24x24 since
        // F51 s1 (2026-09-16), the minimum comfortable target; was 24x20.
        tile.setBounds(0, 0, (int)Layout::kLeftColumnW, (int)Layout::kDefaultTrackH);
        REQUIRE(tile.muteChipBounds().getWidth() == 24);
        REQUIRE(tile.muteChipBounds().getHeight() == 24);
        REQUIRE(tile.soloChipBounds().getWidth() == 24);
        REQUIRE(tile.soloChipBounds().getHeight() == 24);
        REQUIRE(tile.armBounds().getWidth() == 24);
        REQUIRE(tile.armBounds().getHeight() == 24);
    }
    // juce::shutdownJuce_GUI();
}

// T3.5 Item 1: arm is the "*" chip (record-style dot), not a separate/unclear
// third control -- clicking it fires onArmToggled exactly like mute/solo, and
// setTrack(armed=true) both sets its toggle state AND flips the sub-type
// label to include "armed" (README Interactions: "S/(dot) chip glows red...;
// armed track's sub-label reads 'armed'"; design HTML shows "Audio . armed").
TEST_CASE("TrackHeaderComponent arm chip toggles and reflects armed state", "[gui][layout]") {
    // juce::initialiseJuce_GUI();
    {
        TrackHeaderComponent tile;
        Track t; t.id = "trk1"; t.name = "Vocals"; t.type = TrackType::Audio; t.isArmed = false;
        tile.setTrack(t);
        tile.setBounds(0, 0, (int)Layout::kLeftColumnW, (int)Layout::kDefaultTrackH);

        bool armed = false;
        tile.onArmToggled = [&]{ armed = true; };
        // Real click on the arm chip child component -- same G1 pattern as
        // mute/solo, no coordinate-math hit-testing in the parent.
        simulateClick(tile.mArmChipForTest());
        REQUIRE(armed == true);
        REQUIRE(tile.mArmChipForTest().getToggleState() == true);

        // A fresh snapshot with isArmed=true must reflect the armed visual
        // without a user gesture (dontSendNotification path in setTrack).
        Track armedTrack;
        armedTrack.id = "trk1"; armedTrack.name = "Vocals"; armedTrack.type = TrackType::Audio;
        armedTrack.isArmed = true;
        tile.setTrack(armedTrack);
        REQUIRE(tile.mArmChipForTest().getToggleState() == true);
        REQUIRE(tile.subTypeLabelForTest().find("armed") != std::string::npos);
    }
    // juce::shutdownJuce_GUI();
}

// T3.5 Item 2: at the default rowHeight (45px per Track::rowHeight), the
// chip row (three chips + two gaps) and the fader must both actually fit
// inside the tile without overflowing it -- this is the geometry bug Sowily
// flagged as "off center or mis-sized" (a vertical 3-chip stack needs 57px,
// which doesn't fit a 45px tile).
TEST_CASE("TrackHeaderComponent chips and fader fit inside a default-height tile", "[gui][layout]") {
    // juce::initialiseJuce_GUI();
    {
        TrackHeaderComponent tile;
        Track t; t.id = "trk1"; t.name = "Drums";
        tile.setTrack(t);
        const int tileH = 45; // Track::rowHeight default
        tile.setBounds(0, 0, (int)Layout::kLeftColumnW, tileH);

        REQUIRE(tile.muteChipBounds().getY() >= 0);
        REQUIRE(tile.muteChipBounds().getBottom() <= tileH);
        REQUIRE(tile.soloChipBounds().getY() >= 0);
        REQUIRE(tile.soloChipBounds().getBottom() <= tileH);
        REQUIRE(tile.armBounds().getY() >= 0);
        REQUIRE(tile.armBounds().getBottom() <= tileH);

        // Chips read left-to-right M, S, arm (task order) and don't overlap.
        REQUIRE(tile.soloChipBounds().getX() >= tile.muteChipBounds().getRight());
        REQUIRE(tile.armBounds().getX() >= tile.soloChipBounds().getRight());

        // The fader has real width and sits within the tile too.
        auto fb = tile.mFaderForTest().getBounds();
        REQUIRE(fb.getWidth() > 0);
        REQUIRE(fb.getBottom() <= tileH);
    }
    // juce::shutdownJuce_GUI();
}

// Task 3 (M2.5): the left column is now a scrollable stack of one
// TrackHeaderComponent tile per track, replacing the old in-arrange painted
// headers. This proves a tile exists per track, tiles stack top-to-bottom
// (tile 1 sits below tile 0 -- lockstep with the arrange rows), and every
// tile stays inside the 230px left column.
TEST_CASE("Left column stacks track tiles in lockstep with arrange rows", "[gui][layout]") {
    // juce::initialiseJuce_GUI();
    {
        ProjectState project;
        auto engineOwner = TestFixtures::makeEngine();
        AudioEngine& engine = *engineOwner;
        UndoStack undoStack(10);
        auto mainCompOwner = TestFixtures::makeMainComponent(project, engine, undoStack);
        MainComponent& mainComp = *mainCompOwner;
        mainComp.setSize(1280, 720);
        mainComp.buttonClicked(&mainComp.getAddTrackButton());
        mainComp.buttonClicked(&mainComp.getAddTrackButton());
        mainComp.timerCallback(); // force the deferred tile rebuild (harness pattern)

        // (a) one tile per track
        auto* tile0 = mainComp.trackHeaderTileForTest(0);
        auto* tile1 = mainComp.trackHeaderTileForTest(1);
        REQUIRE(tile0 != nullptr);
        REQUIRE(tile1 != nullptr);
        REQUIRE(mainComp.trackHeaderTileForTest(2) == nullptr);

        // (c) tiles sit within the 230px column
        REQUIRE(tile0->getWidth() > 0);
        REQUIRE(tile0->getX() >= 0);
        REQUIRE(tile0->getRight() <= (int)Layout::kLeftColumnW);

        // (b) tile 1 sits directly below tile 0 (lockstep stacking by row height)
        REQUIRE(tile1->getY() > tile0->getY());
    }
    // juce::shutdownJuce_GUI();
}

// ===========================================================================
// Task 5 (M2.5): every arrange-area mouse hit-test re-aimed to the new left
// column origin (arrangeLeftX()=230) after the track headers moved out of the
// arrange band into their own left column. pixelsPerBeat=15, so beat N maps to
// x = 230 + N*15. All tests size the window to 1280x720.
//
// Task 8 update: Task 7 (later in this same milestone) added the
// always-visible menu bar, which getTopBarHeight() folds in -- at 1280px it
// grew from 66 to 89 (menuBarHeight 23 + toolbarRowHeight 66, the >=1240px
// single-row tier). That's a uniform +23px shift to every y-coordinate below
// (originally derived from a topBarHeight=66 assumption): the track area now
// starts at 89+30=119 and track 0 (default rowHeight 45) spans y=[119,164];
// the ruler band is [89,119]. These are the true screen coords a user clicks
// today -- read via mainComp.getTopBarHeight() rather than re-hardcoded, so a
// future toolbar-height change can't silently make these stale again.
// ===========================================================================

// Gesture 1: clicking the ruler at beat 2's new x scrubs the transport there.
// Proves the ruler-scrub branch reads the new origin (x = 230 + 2*15 = 260).
TEST_CASE("Ruler scrub maps x to beat at new arrange origin", "[gui][gestures]") {
    // juce::initialiseJuce_GUI();
    {
        ProjectState project; auto engineOwner = TestFixtures::makeEngine(); AudioEngine& engine = *engineOwner; UndoStack undoStack(10);
        auto mainCompOwner = TestFixtures::makeMainComponent(project, engine, undoStack);
        MainComponent& mainComp = *mainCompOwner;
        mainComp.setSize(1280, 720);
        mainComp.getDeviceManager().removeAudioCallback(&mainComp);
        float topBar = mainComp.getTopBarHeight();
        mainComp.mouseDown(createMockMouseEvent(260.0f, topBar + 15.0f, &mainComp));
        REQUIRE(engine.getPlayheadBeats() == 2.0);
    }
    // juce::shutdownJuce_GUI();
}

// Gesture 2: a click on a region at its new screen coords selects it -- proven
// by Delete removing exactly that region. Region at beat 4 (rx=230+4*15=290),
// length 4 (rw=60), so x=310 lands inside it; y is inside track 0's row body
// (yPos(0) = arrangeRowsTopY()).
TEST_CASE("Region select lands on the region at the new origin", "[gui][gestures]") {
    // juce::initialiseJuce_GUI();
    {
        ProjectState project; auto engineOwner = TestFixtures::makeEngine(); AudioEngine& engine = *engineOwner; UndoStack undoStack(10);
        auto mainCompOwner = TestFixtures::makeMainComponent(project, engine, undoStack);
        MainComponent& mainComp = *mainCompOwner;
        mainComp.setSize(1280, 720);
        mainComp.getDeviceManager().removeAudioCallback(&mainComp);
        mainComp.buttonClicked(&mainComp.getAddTrackButton());
        auto& track = project.tracks[0];
        Region r; r.id = "rgn_sel"; r.type = RegionType::Midi;
        r.startBeat = 4.0; r.lengthBeats = 4.0;
        track.regions.push_back(r);

        float rowY = mainComp.arrangeRowsTopY() + 19.0f;
        mainComp.mouseDown(createMockMouseEvent(310.0f, rowY, &mainComp));
        // The selected region is the one Delete removes.
        REQUIRE(mainComp.keyPressed(juce::KeyPress(juce::KeyPress::deleteKey)));
        REQUIRE(track.regions.empty());
    }
    // juce::shutdownJuce_GUI();
}

// Delete with NOTHING selected must not touch the song. Before 2026-09-16 a
// click on empty lane made the track active and Delete then removed the whole
// track (F51 s2 notes §4.1) -- one stray click cost a track. The deliberate
// route is the track name's right-click menu, and the status line says so.
TEST_CASE("Delete with no region selected keeps the track and says how to delete one", "[gui][gestures]") {
    ProjectState project; auto engineOwner = TestFixtures::makeEngine(); AudioEngine& engine = *engineOwner; UndoStack undoStack(10);
    auto mainCompOwner = TestFixtures::makeMainComponent(project, engine, undoStack);
    MainComponent& mainComp = *mainCompOwner;
    mainComp.setSize(1280, 720);
    mainComp.getDeviceManager().removeAudioCallback(&mainComp);
    mainComp.buttonClicked(&mainComp.getAddTrackButton());
    Region r; r.id = "rgn_keep"; r.type = RegionType::Midi;
    r.startBeat = 4.0; r.lengthBeats = 4.0;
    project.tracks[0].regions.push_back(r);

    // Beat 20 (x = 230 + 20*15 = 530) is empty lane on track 0: the click
    // selects the track but no region.
    float rowY = mainComp.arrangeRowsTopY() + 19.0f;
    mainComp.mouseDown(createMockMouseEvent(530.0f, rowY, &mainComp));
    const auto undoDepthBefore = undoStack.getUndoSize();
    REQUIRE(mainComp.keyPressed(juce::KeyPress(juce::KeyPress::deleteKey)));

    REQUIRE(project.tracks.size() == 1);
    REQUIRE(project.tracks[0].regions.size() == 1);
    CHECK(undoStack.getUndoSize() == undoDepthBefore);
    CHECK(mainComp.getFlashMessage().contains("Delete Track"));
}

// Gesture 3: drag-move drops the clip on the right track and beat at the new
// origin. Grab region (beat 4, len 4) at its middle (x=320) and drag +30px
// (=+2 beats) to x=350 -> startBeat becomes 6, still on track 0.
TEST_CASE("Drag-move clip lands on the right track and beat", "[gui][gestures]") {
    // juce::initialiseJuce_GUI();
    {
        ProjectState project; auto engineOwner = TestFixtures::makeEngine(); AudioEngine& engine = *engineOwner; UndoStack undoStack(10);
        auto mainCompOwner = TestFixtures::makeMainComponent(project, engine, undoStack);
        MainComponent& mainComp = *mainCompOwner;
        mainComp.setSize(1280, 720);
        mainComp.getDeviceManager().removeAudioCallback(&mainComp);
        mainComp.buttonClicked(&mainComp.getAddTrackButton());
        auto& track = project.tracks[0];
        Region r; r.id = "rgn_move"; r.type = RegionType::Midi;
        r.startBeat = 4.0; r.lengthBeats = 4.0;
        track.regions.push_back(r);

        float rowY = mainComp.arrangeRowsTopY() + 19.0f;
        mainComp.mouseDown(createMockMouseEvent(320.0f, rowY, &mainComp));
        mainComp.mouseDrag(createMockMouseEvent(350.0f, rowY, &mainComp));
        mainComp.mouseUp(createMockMouseEvent(350.0f, rowY, &mainComp));
        REQUIRE(track.regions.size() == 1);
        REQUIRE(track.regions[0].startBeat == 6.0);
    }
    // juce::shutdownJuce_GUI();
}

// Gesture 4: trim-left and trim-right are region-relative (they key off the
// region rect's edges, not any header x) and must stay correct at the new
// origin. Region beat 4 (rx=290) len 8 (rw=120) -> rect x=[290,410]. Trimming
// the left edge to beat 2 lengthens it to 10; trimming the right edge to beat
// 14 also yields length 10. x=260 -> beat 2, x=440 -> beat 14 (both exact,
// snap-independent).
TEST_CASE("Trim-left and trim-right stay region-relative at the new origin", "[gui][gestures]") {
    // juce::initialiseJuce_GUI();
    {
        ProjectState project; auto engineOwner = TestFixtures::makeEngine(); AudioEngine& engine = *engineOwner; UndoStack undoStack(10);
        auto mainCompOwner = TestFixtures::makeMainComponent(project, engine, undoStack);
        MainComponent& mainComp = *mainCompOwner;
        mainComp.setSize(1280, 720);
        mainComp.getDeviceManager().removeAudioCallback(&mainComp);
        mainComp.buttonClicked(&mainComp.getAddTrackButton());
        // Re-read each time: UndoStack wraps every command in a SnapshotCommand whose
        // undo() deserialises the whole project, so a reference held across an undo
        // dangles. No expected value in this test is changed.
        auto track = [&]() -> Track& { return project.tracks[0]; };
        Region r; r.id = "rgn_trim"; r.type = RegionType::Midi;
        r.startBeat = 4.0; r.lengthBeats = 8.0;
        track().regions.push_back(r);

        float rowY = mainComp.arrangeRowsTopY() + 19.0f;

        // Trim-left: grab the left 8px zone (x=293, offset 3) and pull to beat 2.
        mainComp.mouseDown(createMockMouseEvent(293.0f, rowY, &mainComp));
        mainComp.mouseDrag(createMockMouseEvent(260.0f, rowY, &mainComp));
        mainComp.mouseUp(createMockMouseEvent(260.0f, rowY, &mainComp));
        REQUIRE(track().regions[0].startBeat == 2.0);
        REQUIRE(track().regions[0].lengthBeats == 10.0);
        undoStack.undo(project);
        REQUIRE(track().regions[0].startBeat == 4.0);
        REQUIRE(track().regions[0].lengthBeats == 8.0);

        // Trim-right: grab the right 8px zone (x=407, offset 117 of rw=120) and
        // push the end to beat 14.
        mainComp.mouseDown(createMockMouseEvent(407.0f, rowY, &mainComp));
        mainComp.mouseDrag(createMockMouseEvent(440.0f, rowY, &mainComp));
        mainComp.mouseUp(createMockMouseEvent(440.0f, rowY, &mainComp));
        REQUIRE(track().regions[0].startBeat == 4.0);
        REQUIRE(track().regions[0].lengthBeats == 10.0);
    }
    // juce::shutdownJuce_GUI();
}

// Gesture 5: the track-height resize handle fires only inside the arrange band
// [arrangeLeftX, arrangeRightX]. Track 0 (rowHeight Layout::kDefaultTrackH) bottom-edge band is
// y=[yPos(0)+kDefaultTrackH-5, yPos(0)+kDefaultTrackH]. A drag at x=200 (inside the 230px left column, where the tiles
// now live) must NOT resize; the same drag at x=260 (in the arrange) must.
TEST_CASE("Track-height resize fires only within the arrange band", "[gui][gestures]") {
    // juce::initialiseJuce_GUI();
    {
        ProjectState project; auto engineOwner = TestFixtures::makeEngine(); AudioEngine& engine = *engineOwner; UndoStack undoStack(10);
        auto mainCompOwner = TestFixtures::makeMainComponent(project, engine, undoStack);
        MainComponent& mainComp = *mainCompOwner;
        mainComp.setSize(1280, 720);
        mainComp.getDeviceManager().removeAudioCallback(&mainComp);
        mainComp.buttonClicked(&mainComp.getAddTrackButton());
        auto& track = project.tracks[0];
        REQUIRE(track.rowHeight == Layout::kDefaultTrackH);

        // Resize band is the row's last 5px: y=[yPos(0)+kDefaultTrackH-5, yPos(0)+kDefaultTrackH],
        // yPos(0) follows the ruler and global lanes.
        float handleY = mainComp.arrangeRowsTopY() + Layout::kDefaultTrackH - 2.0f;

        // Left column (x=200): no resize -- that band belongs to the tile.
        mainComp.mouseDown(createMockMouseEvent(200.0f, handleY, &mainComp));
        mainComp.mouseDrag(createMockMouseEvent(200.0f, handleY + 30.0f, &mainComp));
        mainComp.mouseUp(createMockMouseEvent(200.0f, handleY + 30.0f, &mainComp));
        REQUIRE(track.rowHeight == Layout::kDefaultTrackH);

        // Arrange (x=260): resize fires, growing the row by the 30px drag.
        mainComp.mouseDown(createMockMouseEvent(260.0f, handleY, &mainComp));
        mainComp.mouseDrag(createMockMouseEvent(260.0f, handleY + 30.0f, &mainComp));
        mainComp.mouseUp(createMockMouseEvent(260.0f, handleY + 30.0f, &mainComp));
        REQUIRE(track.rowHeight == Layout::kDefaultTrackH + 30.0f);
    }
    // juce::shutdownJuce_GUI();
}

// Gesture 6: double-clicking empty arrange space in automation mode adds a
// point at the clicked beat, using the new origin. x=320 -> beat 6.
TEST_CASE("Add-automation double-click uses the new origin", "[gui][gestures]") {
    // juce::initialiseJuce_GUI();
    {
        ProjectState project; auto engineOwner = TestFixtures::makeEngine(); AudioEngine& engine = *engineOwner; UndoStack undoStack(10);
        auto mainCompOwner = TestFixtures::makeMainComponent(project, engine, undoStack);
        MainComponent& mainComp = *mainCompOwner;
        mainComp.setSize(1280, 720);
        mainComp.getDeviceManager().removeAudioCallback(&mainComp);
        mainComp.buttonClicked(&mainComp.getAddTrackButton());
        auto& track = project.tracks[0];
        mainComp.getAutomationButton().setToggleState(true, juce::sendNotification);
        REQUIRE(mainComp.isAutomationModeActive());

        float rowY = mainComp.arrangeRowsTopY() + 19.0f;
        mainComp.mouseDoubleClick(createMockMouseEvent(320.0f, rowY, &mainComp));
        REQUIRE(track.automationLanes.size() == 1);
        REQUIRE(track.automationLanes[0].points.size() == 1);
        REQUIRE(track.automationLanes[0].points[0].beat == 6.0);
    }
    // juce::shutdownJuce_GUI();
}

// Gesture 7: the now-dead painted-header hit-tests are GONE. Clicking the old
// arm-dot coords (x=235-251) must NOT toggle arm, and clicking the old color
// swatch coords (x=258-270) must NOT open the picker -- instead that click
// falls through to the arrange and seeks the playhead. Before Task 5 these
// coords fired arm/swatch (this test is RED); after, they don't.
TEST_CASE("Old painted-header coords no longer arm or open color", "[gui][gestures]") {
    // juce::initialiseJuce_GUI();
    {
        ProjectState project; auto engineOwner = TestFixtures::makeEngine(); AudioEngine& engine = *engineOwner; UndoStack undoStack(10);
        auto mainCompOwner = TestFixtures::makeMainComponent(project, engine, undoStack);
        MainComponent& mainComp = *mainCompOwner;
        mainComp.setSize(1280, 720);
        mainComp.getDeviceManager().removeAudioCallback(&mainComp);
        mainComp.buttonClicked(&mainComp.getAddTrackButton());
        auto& track = project.tracks[0];
        REQUIRE(track.isArmed == false);

        // Old arm-dot band: x in [235,251], y = yPos(0)+12.. = [108,124].
        mainComp.mouseDown(createMockMouseEvent(240.0f, 116.0f, &mainComp));
        REQUIRE(track.isArmed == false); // arm hit-test removed -- tile owns arm

        // Old swatch band: x in [258,270]. x=260 -> beat 2; the click now seeks
        // the arrange rather than opening the color picker.
        mainComp.mouseDown(createMockMouseEvent(260.0f, 116.0f, &mainComp));
        REQUIRE(engine.getPlayheadBeats() == 2.0);
    }
    // juce::shutdownJuce_GUI();
}

// ===========================================================================
// Task 6 (M2.5): ONE docked 280px right column that shows the Loops browser by
// default and swaps to the interim MixerPanel. The bottom mixer strip and the
// right param strip are retired; every control they held moves into the tile
// (T2) or the MixerPanel (this task). Loops and Mixer toolbar buttons are
// mutually-exclusive selectors; clicking the active one hides the column.
// ===========================================================================

// (a) Loops docks at getWidth()-280, 280 wide, visible by default; and
// (c) arrangeRightX() shrinks by exactly 280 while a column is docked; and
// (b) clicking Mixer swaps the column to the MixerPanel and hides Loops;
// clicking Mixer again hides the column entirely (arrange goes full width).
TEST_CASE("Right column docks Loops by default and swaps to Mixer", "[gui][layout]") {
    // juce::initialiseJuce_GUI();
    {
        ProjectState project; auto engineOwner = TestFixtures::makeEngine(); AudioEngine& engine = *engineOwner; UndoStack undoStack(10);
        auto mainCompOwner = TestFixtures::makeMainComponent(project, engine, undoStack);
        MainComponent& mainComp = *mainCompOwner;
        mainComp.setSize(1280, 720);

        // (a) Loops is the docked column by default.
        REQUIRE(mainComp.getLoopBrowserPanel() != nullptr);
        REQUIRE(mainComp.getLoopBrowserPanel()->isVisible());
        REQUIRE(mainComp.getLoopBrowserPanel()->getWidth() == (int)Layout::kRightColumnW);
        REQUIRE(mainComp.getLoopBrowserPanel()->getX() == 1280 - (int)Layout::kRightColumnW);

        // (c) arrange right edge accounts for the 280 column.
        REQUIRE(mainComp.arrangeRightXForTest() == 1280.0f - (float)Layout::kRightColumnW);

        // (b) click Mixer -> Loops hides, the MixerPanel becomes the column.
        mainComp.buttonClicked(&mainComp.getMixerToggleButtonForTest());
        REQUIRE_FALSE(mainComp.getLoopBrowserPanel()->isVisible());
        REQUIRE(mainComp.mixerPanelVisibleForTest());
        REQUIRE(mainComp.getMixerPanelForTest()->getWidth() == (int)Layout::kRightColumnW);
        REQUIRE(mainComp.getMixerPanelForTest()->getX() == 1280 - (int)Layout::kRightColumnW);
        // arrange edge unchanged: a column (now Mixer) is still docked.
        REQUIRE(mainComp.arrangeRightXForTest() == 1280.0f - (float)Layout::kRightColumnW);

        // Clicking the active selector again hides the column; arrange is full.
        mainComp.buttonClicked(&mainComp.getMixerToggleButtonForTest());
        REQUIRE_FALSE(mainComp.mixerPanelVisibleForTest());
        REQUIRE_FALSE(mainComp.getLoopBrowserPanel()->isVisible());
        REQUIRE(mainComp.arrangeRightXForTest() == 1280.0f);
    }
    // juce::shutdownJuce_GUI();
}

// (d) G2 guard: controls relocated from the retired strips are not silently
// dropped -- they are children of the MixerPanel, so docking the Mixer column
// makes them reachable. Proves the instrument picker (from the old param strip)
// and master volume (from the old bottom mixer strip) now live in the panel.
TEST_CASE("Relocated controls live inside the Mixer panel (G2)", "[gui][layout]") {
    // juce::initialiseJuce_GUI();
    {
        ProjectState project; auto engineOwner = TestFixtures::makeEngine(); AudioEngine& engine = *engineOwner; UndoStack undoStack(10);
        auto mainCompOwner = TestFixtures::makeMainComponent(project, engine, undoStack);
        MainComponent& mainComp = *mainCompOwner;
        mainComp.setSize(1280, 720);

        auto* panel = mainComp.getMixerPanelForTest();
        REQUIRE(panel != nullptr);
        REQUIRE(mainComp.getInstrumentPickerComboForTest().getParentComponent() == panel);
        REQUIRE(mainComp.getMasterVolumeSliderForTest().getParentComponent() == panel);

        // With the Mixer column docked the panel is visible, so its master-
        // volume child is on the visible parent chain -- genuinely reachable.
        mainComp.buttonClicked(&mainComp.getMixerToggleButtonForTest());
        REQUIRE(panel->isVisible());
        REQUIRE(mainComp.getMasterVolumeSliderForTest().isVisible());
    }
    // juce::shutdownJuce_GUI();
}

// Review fix (fix wave 1): layoutMixerPanelPerTrack only ran from
// layoutWidgets()/resized(); track SELECTION (the tile's onSelect callback)
// set mActiveTrackId but never re-ran that layout directly. With the Mixer
// panel docked, selecting a different track must move the docked per-track
// pan/insert/input routing controls onto the newly-active track -- the
// previous track's routing widgets must no longer be the visible/reachable
// ones in the panel (editing them would otherwise edit the wrong track).
// This also covers the panel header: setTrack()/clearTrack() were wired but
// unused, so mTrackNameLabel stayed blank across selection.
TEST_CASE("Mixer panel per-track controls follow track selection", "[gui][layout]") {
    // juce::initialiseJuce_GUI();
    {
        ProjectState project;
        auto engineOwner = TestFixtures::makeEngine();
        AudioEngine& engine = *engineOwner;
        UndoStack undoStack(10);
        auto mainCompOwner = TestFixtures::makeMainComponent(project, engine, undoStack);
        MainComponent& mainComp = *mainCompOwner;
        mainComp.setSize(1280, 720);
        mainComp.buttonClicked(&mainComp.getAddTrackButton());
        mainComp.buttonClicked(&mainComp.getAddTrackButton());
        mainComp.timerCallback(); // force the deferred tile rebuild (harness pattern)

        // Dock the Mixer column.
        mainComp.buttonClicked(&mainComp.getMixerToggleButtonForTest());
        REQUIRE(mainComp.mixerPanelVisibleForTest());
        auto* panel = mainComp.getMixerPanelForTest();
        REQUIRE(panel != nullptr);

        auto* tileA = mainComp.trackHeaderTileForTest(0);
        auto* tileB = mainComp.trackHeaderTileForTest(1);
        REQUIRE(tileA != nullptr);
        REQUIRE(tileB != nullptr);
        auto* panA = mainComp.panSliderForTest(0);
        auto* panB = mainComp.panSliderForTest(1);
        REQUIRE(panA != nullptr);
        REQUIRE(panB != nullptr);
        REQUIRE(project.tracks.size() == 2);
        std::string nameA = project.tracks[0].name;
        std::string nameB = project.tracks[1].name;

        // Select track A: its pan control is the one docked+visible in the
        // panel; track B's is not. The panel header must name track A (setTrack
        // was wired-but-unused, so this stayed blank before the fix).
        simulateClick(*tileA);
        REQUIRE(panA->isVisible());
        REQUIRE(panA->getParentComponent() == panel);
        REQUIRE_FALSE(panB->isVisible());
        REQUIRE(panel->trackNameForTest().toStdString() == nameA);

        // Select track B: the routing widget shown in the panel must now be
        // track B's -- track A's pan control must stop being the
        // active/visible one (this is the RED assertion pre-fix: selection
        // alone never re-ran layoutMixerPanelPerTrack, so panA stayed put).
        // The header must also switch to naming track B.
        simulateClick(*tileB);
        REQUIRE(panB->isVisible());
        REQUIRE(panB->getParentComponent() == panel);
        REQUIRE_FALSE(panA->isVisible());
        REQUIRE(panel->trackNameForTest().toStdString() == nameB);
    }
    // juce::shutdownJuce_GUI();
}

// The same invariant as the test above, reached the way a user actually
// reaches it: by clicking the track's LANE in the arrange area instead of its
// tile in the left column.
//
// Fix wave 1 routed the tile's onSelect through updateParamsPanel(), which
// re-runs layoutMixerPanelPerTrack -- and the test above froze that one path.
// Every arrange-area selection site (MainComponent.cpp mouseDown, region hit,
// empty-lane click, region drag/trim start) assigned mActiveTrackId and then
// called only repaint(), which in JUCE schedules a paint and never re-runs
// layout. So the docked Mixer panel kept showing the PREVIOUSLY selected
// track's insert list -- and because each list's "+ Add Effect" callback has
// its destination track id bound at construction (wireInsertList), the next
// effect added went to the wrong track while the panel looked right.
//
// Sowily found this by ear: effects he added after clicking into a second
// track's lane landed on the first track, and the panel never cleared.
TEST_CASE("Mixer panel per-track controls follow ARRANGE-AREA track selection", "[gui][layout]") {
    {
        ProjectState project;
        auto engineOwner = TestFixtures::makeEngine();
        AudioEngine& engine = *engineOwner;
        UndoStack undoStack(10);
        auto mainCompOwner = TestFixtures::makeMainComponent(project, engine, undoStack);
        MainComponent& mainComp = *mainCompOwner;
        mainComp.setSize(1280, 720);
        mainComp.buttonClicked(&mainComp.getAddTrackButton());
        mainComp.buttonClicked(&mainComp.getAddTrackButton());
        mainComp.timerCallback(); // force the deferred tile rebuild (harness pattern)

        mainComp.buttonClicked(&mainComp.getMixerToggleButtonForTest());
        REQUIRE(mainComp.mixerPanelVisibleForTest());
        auto* panel = mainComp.getMixerPanelForTest();
        REQUIRE(panel != nullptr);
        REQUIRE(project.tracks.size() == 2);

        auto* fxA = mainComp.insertListForTest(0);
        auto* fxB = mainComp.insertListForTest(1);
        REQUIRE(fxA != nullptr);
        REQUIRE(fxB != nullptr);

        // Start on track A through the known-good tile path.
        auto* tileA = mainComp.trackHeaderTileForTest(0);
        REQUIRE(tileA != nullptr);
        simulateClick(*tileA);
        REQUIRE(fxA->isVisible());
        REQUIRE(fxA->getParentComponent() == panel);
        REQUIRE_FALSE(fxB->isVisible());

        // Now select track B by clicking inside its lane, left of the right
        // column so the hit lands in the arrange band and not on the panel.
        const float laneX = mainComp.arrangeRightXForTest() - 40.0f;
        const float laneY = mainComp.trackRowCentreYForTest(1);
        mainComp.mouseDown(createMockMouseEvent(laneX, laneY, &mainComp));
        mainComp.mouseUp(createMockMouseEvent(laneX, laneY, &mainComp));

        REQUIRE(project.tracks[1].id == mainComp.activeTrackIdForTest());

        // RED before the fix: the panel still showed track A's effects list,
        // whose add-effect callback is bound to track A.
        REQUIRE(fxB->isVisible());
        REQUIRE(fxB->getParentComponent() == panel);
        REQUIRE_FALSE(fxA->isVisible());
        REQUIRE(panel->trackNameForTest().toStdString() == project.tracks[1].name);
    }
}

// Task 7 (M2.5): the toolbar's standalone File button is retired in favour of
// an always-visible File/Edit/View/Track/Playback/Options/Help menu bar
// (juce::MenuBarComponent + AppMenuBarModel). This asserts the model exposes
// exactly those 7 top-level names, and that "file_btn" -- the id the old
// button would have serialized under in collectGeometries() -- is gone from
// the toolbar's geometry.
TEST_CASE("Menu bar present, File button removed", "[gui][layout]") {
    // juce::initialiseJuce_GUI();
    {
        ProjectState project;
        auto engineOwner = TestFixtures::makeEngine();
        AudioEngine& engine = *engineOwner;
        UndoStack undoStack(10);
        auto mainCompOwner = TestFixtures::makeMainComponent(project, engine, undoStack);
        MainComponent& mainComp = *mainCompOwner;
        mainComp.setSize(1280, 720);

        auto names = mainComp.menuBarNamesForTest();
        REQUIRE(names.contains("File"));
        REQUIRE(names.contains("Playback"));
        REQUIRE(names.size() == 7);

        // File button gone from serialized toolbar geometry -- but prove the
        // accessor can actually detect a control too, or the negative above
        // passes by construction ("file_btn" never existed as a key either
        // way): a control that genuinely IS in collectGeometries() must be
        // found.
        REQUIRE_FALSE(mainComp.toolbarHasControlForTest("file_btn"));
        REQUIRE(mainComp.toolbarHasControlForTest("play_btn"));
    }
    // juce::shutdownJuce_GUI();
}

// Review fix (post Task 7): the menu's New must not reset the project
// unconditionally -- it has to go through the same askToSaveChanges() guard
// the old File-button popup used, or a menu click silently discards unsaved
// work (this was the regression: cb.newProject called createNewProject()
// directly). JUCE's PopupMenu is an async native popup a headless test can't
// click into, so invokeMenuActionForTest() drives
// AppMenuBarModel::menuItemSelected() directly with the documented item ID
// (AppMenuBarModel::kFileNew).
//
// This build has JUCE_MODAL_LOOPS_PERMITTED off and no public API to spin
// the message queue in a headless test (see simulateClick()'s comment
// above), so askToSaveChanges's confirmation dialog can't be driven to
// completion here -- AlertWindow::showYesNoCancelBox defers even creating
// the window to an AsyncUpdater callback that only fires once something
// pumps the message loop, which never happens in this test binary. That
// means the window is never actually materialised here; it's provably
// never reached synchronously, which is exactly the property this test
// needs. Each half of the guard is proven without needing the dialog
// answered:
TEST_CASE("Menu bar File -> New is guarded and still resets when confirmed", "[gui][layout]") {
    // juce::initialiseJuce_GUI();
    {
        ProjectState project;
        auto engineOwner = TestFixtures::makeEngine();
        AudioEngine& engine = *engineOwner;
        UndoStack undoStack(10);
        auto mainCompOwner = TestFixtures::makeMainComponent(project, engine, undoStack);
        MainComponent& mainComp = *mainCompOwner;
        mainComp.setSize(1280, 720);

        // -- Guarded: with unsaved changes present, New must NOT reset
        // synchronously. askToSaveChanges only resolves once a (real) dialog
        // is answered, so an immediate reset here would mean the menu
        // bypassed the guard and called createNewProject() directly again.
        mainComp.buttonClicked(&mainComp.getAddTrackButton());
        REQUIRE(project.tracks.size() == 1);
        REQUIRE(undoStack.hasUnsavedChanges());

        mainComp.invokeMenuActionForTest(0, AppMenuBarModel::kFileNew);
        REQUIRE(project.tracks.size() == 1); // still there -- a confirmation would be pending, not answered

        // -- Still resets when confirmed: with nothing unsaved,
        // askToSaveChanges short-circuits straight to its continuation(true)
        // (no dialog needed), so the real menu path really does still reach
        // createNewProject().
        undoStack.setHasUnsavedChanges(false);
        mainComp.invokeMenuActionForTest(0, AppMenuBarModel::kFileNew);
        REQUIRE(project.tracks.size() == 0);
    }
    // juce::shutdownJuce_GUI();
}

// createNewProject() itself must remain an unguarded, direct reset -- other
// callers (the askToSaveChanges continuation above, any startup/test path)
// still need to call it without a second confirmation layered on top. The
// guard belongs at the menu callback only (see initMenuBar()), not inside
// this method.
TEST_CASE("createNewProject resets the project directly, without a guard", "[gui][layout]") {
    // juce::initialiseJuce_GUI();
    {
        ProjectState project;
        auto engineOwner = TestFixtures::makeEngine();
        AudioEngine& engine = *engineOwner;
        UndoStack undoStack(10);
        auto mainCompOwner = TestFixtures::makeMainComponent(project, engine, undoStack);
        MainComponent& mainComp = *mainCompOwner;
        mainComp.setSize(1280, 720);

        mainComp.buttonClicked(&mainComp.getAddTrackButton());
        REQUIRE(project.tracks.size() == 1);
        REQUIRE(undoStack.hasUnsavedChanges());

        mainComp.createNewProject();
        REQUIRE(project.tracks.size() == 0);
    }
    // juce::shutdownJuce_GUI();
}

TEST_CASE("Toolbar tier chooser prevents overlapping at any window width", "[gui][layout]") {
    ProjectState project;
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    UndoStack undoStack(10);
    auto mainCompOwner = TestFixtures::makeMainComponent(project, engine, undoStack);
    MainComponent& mainComp = *mainCompOwner;
    
    // Test the chooser with and without the Finish button visible
    for (bool showFinish : { false, true }) {
        if (showFinish) {
            mainComp.invokeMenuActionForTest(5, AppMenuBarModel::kOptionsShowFinishButton);
        }
        
        // Sweep widths from 500 to 2000 in 10px steps
        for (int w = 500; w <= 2000; w += 10) {
            mainComp.setSize(w, 720);
            
            // Gather all visible toolbar components that are children of MainComponent
            std::vector<juce::Component*> toolbarComponents;
            for (auto* c : {
                (juce::Component*)&mainComp.getScissorsButtonForTest(),
                (juce::Component*)&mainComp.getUndoButtonForTest(),
                (juce::Component*)&mainComp.getRedoButtonForTest(),
                (juce::Component*)&mainComp.getPlayButtonForTest(),
                (juce::Component*)&mainComp.getStopButtonForTest(),
                (juce::Component*)&mainComp.getRecordButtonForTest(),
                (juce::Component*)&mainComp.getLcdForTest(),
                (juce::Component*)&mainComp.getSnapComboForTest(),
                (juce::Component*)&mainComp.getMetronomeButtonForTest(),
                (juce::Component*)&mainComp.getCountInButtonForTest(),
                (juce::Component*)&mainComp.getMusicalTypingButtonForTest(),
                (juce::Component*)&mainComp.getMenuButtonForTest(),
                (juce::Component*)&mainComp.getOverflowButtonForTest(),
                (juce::Component*)&mainComp.getPanelsButtonForTest(),
                (juce::Component*)&mainComp.getHelpButtonForTest(),
                (juce::Component*)&mainComp.getFinishButtonForTest(),
                (juce::Component*)&mainComp.getMixerToggleButtonForTest(),
                (juce::Component*)&mainComp.getAutomationButtonForTest(),
                (juce::Component*)&mainComp.getLoopBrowserButtonForTest()
            }) {
                if (c->isVisible() && c->getParentComponent() == &mainComp) {
                    toolbarComponents.push_back(c);
                }
            }
            
            // Assert no two visible toolbar components' bounds intersect
            for (size_t i = 0; i < toolbarComponents.size(); ++i) {
                for (size_t j = i + 1; j < toolbarComponents.size(); ++j) {
                    auto boundsI = toolbarComponents[i]->getBounds();
                    auto boundsJ = toolbarComponents[j]->getBounds();
                    bool intersects = boundsI.intersects(boundsJ);
                    if (intersects) {
                        UNSCOPED_INFO("Overlap detected at width " << w 
                                      << " between components: " 
                                      << toolbarComponents[i]->getName().toStdString() 
                                      << " (" << boundsI.toString().toStdString() << ") and "
                                      << toolbarComponents[j]->getName().toStdString()
                                      << " (" << boundsJ.toString().toStdString() << ")");
                        REQUIRE(false);
                    }
                }
            }
        }
        
        // Toggle preference back if we enabled it
        if (showFinish) {
            mainComp.invokeMenuActionForTest(5, AppMenuBarModel::kOptionsShowFinishButton);
        }
    }
    SUCCEED("No overlaps detected");
}
