/*
==============================================================================
    test_f32c_sitting4_the_lane_agrees_with_the_ruler.cpp
    F32c sitting 4 repair -- the tempo lane draws where the ruler says.

    FOUND BY SOWILY, 2026-09-04, in his own window, on the milestone this session
    had already marked complete: "when I open that view temp, the temp changes
    seem placed out of time with where they actually begin in the song. Its not
    intuitive because of that."

    THE DEFECT. TimelineTransform::getXForBeat returns the ARRANGEMENT's x --
    `timelineStartX + beat * pixelsPerBeat - scrollX`, where MainComponent.cpp:2022
    sets timelineStartX to arrangeLeftX(). TempoLaneComponent and
    TimeSignatureStripComponent painted and hit-tested with that number as though
    it were their OWN x, and MainComponent.cpp:2063 had already set their left
    edge to arrangeLeftX(). The offset was counted twice.

    WHY IT LOOKED FINE FROM THE INSIDE. Drawing and hit-testing made the SAME
    error, so a dragged node followed the pointer exactly and the lane was
    perfectly self-consistent. Only the ruler disagreed -- and the ruler is the
    only thing a person reads it against. That is why this test asserts the lane
    against the transform the ruler uses, and never against the lane's own
    arithmetic: a test written in the lane's coordinates would have passed all
    morning.

    WHERE THE EXPECTED VALUES COME FROM. The fixture below is a deliberately
    round arrangement, so every expected number can be read off the requirement:

        timelineStartX  = 300 px   (the track-header column is 300 wide)
        pixelsPerBeat   =  20 px
        scrollX         =   0
        the lane is placed at x = 300, the arrangement's left edge

    A person looking at that window sees bar 1 at screen x = 300. So:

        beat  0 is at screen x = 300 -> the lane's OWN x =   0
        beat 16 is at screen x = 620 -> the lane's OWN x = 320
        beat 24 is at screen x = 780 -> the lane's OWN x = 480

    Before the repair the lane drew beat 0 at its own x = 300, i.e. screen x =
    600 -- bar 6 -- and read a click at its own x = 320 as beat 1 instead of 16.
==============================================================================
*/

#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>

#include <state/StateModels.h>
#include <state/UndoStack.h>
#include <ui/TempoLaneComponent.h>
#include <ui/TimeSignatureStripComponent.h>
#include <ui/TimelineTransform.h>
#include "TestFixtures.h"

#include <engine/AudioEngine.h>

using namespace MusiqueBox;
using Catch::Approx;

namespace {

constexpr float kHeaderColumnWidth = 300.0f;  // where the arrangement starts
constexpr float kPixelsPerBeat = 20.0f;
constexpr int kLaneWidth = 900;
constexpr int kLaneHeight = 60;

TimelineTransform arrangementTransform() {
    TimelineTransform t;
    t.timelineStartX = kHeaderColumnWidth;
    t.pixelsPerBeat = kPixelsPerBeat;
    t.scrollX = 0.0f;
    return t;
}

/** What the RULER puts at this beat, in screen x. Deliberately written out here
    rather than called through the component under test. */
float rulerScreenXForBeat(double beat) {
    return kHeaderColumnWidth + static_cast<float>(beat) * kPixelsPerBeat;
}

ProjectState projectWithThreeTempos() {
    ProjectState p;
    p.bpm = 120.0;
    p.tempoMap.events.push_back(TempoEvent{"te_1",  0.0, 120.0, TempoCurveType::Step});
    p.tempoMap.events.push_back(TempoEvent{"te_2", 16.0,  90.0, TempoCurveType::Step});
    p.tempoMap.events.push_back(TempoEvent{"te_3", 24.0,  60.0, TempoCurveType::Step});
    p.tempoMap.sortEvents();
    return p;
}

} // namespace

TEST_CASE("F32c s4 repair - a tempo node sits over the bar it starts on",
          "[f32c][f32c_s4][tempo_lane][gui]") {
    ProjectState project = projectWithThreeTempos();
    UndoStack undo(20);
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    const TimelineTransform transform = arrangementTransform();

    TempoLaneComponent lane(project, undo, engine, transform);
    // Exactly where MainComponent puts it: the arrangement's left edge.
    lane.setBounds(static_cast<int>(kHeaderColumnWidth), 120, kLaneWidth, kLaneHeight);

    for (const auto& ev : project.tempoMap.events) {
        const float laneLocalX = lane.localXForBeat(ev.startBeat);
        const float onScreen = laneLocalX + static_cast<float>(lane.getX());
        const float rulerX = rulerScreenXForBeat(ev.startBeat);

        UNSCOPED_INFO("[F32c s4] " << ev.id << " at beat " << ev.startBeat
                      << ": lane draws it at screen x " << onScreen
                      << "; the ruler puts that beat at " << rulerX);

        // The whole bug, in one assertion: the dot and the bar line agree.
        REQUIRE(onScreen == Approx(rulerX).margin(0.5));
    }

    // And the dot a person sees is the dot the mouse grabs.
    for (size_t i = 0; i < project.tempoMap.events.size(); ++i) {
        const auto& ev = project.tempoMap.events[i];
        const int x = static_cast<int>(std::lround(lane.localXForBeat(ev.startBeat)));
        const int y = static_cast<int>(std::lround(lane.bpmToY(ev.bpm)));
        UNSCOPED_INFO("[F32c s4] hit-test at the drawn point of " << ev.id
                      << " (lane-local " << x << "," << y << ")");
        REQUIRE(lane.findNodeAt(x, y) == static_cast<int>(i));
    }
}

TEST_CASE("F32c s4 repair - a click lands on the beat under the pointer, not fifteen earlier",
          "[f32c][f32c_s4][tempo_lane][gui]") {
    ProjectState project = projectWithThreeTempos();
    UndoStack undo(20);
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    const TimelineTransform transform = arrangementTransform();

    TempoLaneComponent lane(project, undo, engine, transform);
    lane.setBounds(static_cast<int>(kHeaderColumnWidth), 120, kLaneWidth, kLaneHeight);

    // Three beats a person might drop a node on, and the lane-local x each one is
    // drawn at. A click there must read back as that same beat.
    for (double beat : {0.0, 8.0, 16.0, 24.0, 31.5}) {
        const float localX = lane.localXForBeat(beat);
        const double readBack = lane.beatForLocalX(localX);
        UNSCOPED_INFO("[F32c s4] beat " << beat << " is drawn at lane-local x "
                      << localX << "; a click there reads back as beat " << readBack);
        REQUIRE(readBack == Approx(beat).margin(0.01));
    }

    // The error this replaces was not small and not random: it was the header
    // column, in beats. Assert its size explicitly, so a partial fix that halves
    // it cannot pass.
    const double beatsInTheHeaderColumn = kHeaderColumnWidth / kPixelsPerBeat;  // 15.0
    const double naive = transform.getBeatForX(lane.localXForBeat(16.0));       // the old code
    UNSCOPED_INFO("[F32c s4] reading the lane's own x as an arrangement x gives beat "
                  << naive << " for beat 16 -- " << beatsInTheHeaderColumn << " beats early");
    REQUIRE(naive == Approx(16.0 - beatsInTheHeaderColumn).margin(0.01));
}

TEST_CASE("F32c s4 repair - the signature strip sits over its bar too",
          "[f32c][f32c_s4][tempo_lane][gui]") {
    ProjectState project;
    project.bpm = 120.0;
    project.timeSignatureMap.events.push_back(TimeSignatureEvent{"ts_1",  0.0, 4, 4});
    project.timeSignatureMap.events.push_back(TimeSignatureEvent{"ts_2", 12.0, 3, 4});

    UndoStack undo(20);
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    const TimelineTransform transform = arrangementTransform();

    TimeSignatureStripComponent strip(project, undo, engine, transform);
    strip.setBounds(static_cast<int>(kHeaderColumnWidth), 98, kLaneWidth, 22);

    for (const auto& ev : project.timeSignatureMap.events) {
        const float onScreen = strip.localXForBeat(ev.startBeat) + static_cast<float>(strip.getX());
        UNSCOPED_INFO("[F32c s4] signature " << ev.id << " at beat " << ev.startBeat
                      << " draws at screen x " << onScreen
                      << "; the ruler puts that beat at " << rulerScreenXForBeat(ev.startBeat));
        REQUIRE(onScreen == Approx(rulerScreenXForBeat(ev.startBeat)).margin(0.5));
    }

    // The strip's own click path, round-tripped the same way.
    for (double beat : {0.0, 12.0, 20.0}) {
        REQUIRE(strip.beatForLocalX(strip.localXForBeat(beat)) == Approx(beat).margin(0.01));
    }
}
