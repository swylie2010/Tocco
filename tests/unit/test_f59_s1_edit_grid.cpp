/** F59 stage 1: snap and arrow-key nudge share one grid that knows the time
 * signature. Expected values are hand-computed from music arithmetic:
 * 4/4 bar = 4 beats, 3/4 bar = 3 beats, 6/8 bar = 3 quarter-note beats.
 * Pure functions; no project, no GUI.
 */
#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>
#include <ui/EditGrid.h>

using namespace MusiqueBox;
using Catch::Approx;

TEST_CASE("F59 s1: every snap choice has its own nudge, including Off", "[f59s1][grid]") {
    TimeSignatureMap none;
    CHECK(nudgeStepBeats(SnapChoice::Bar, 0.0, none, 4, 4) == Approx(4.0));
    CHECK(nudgeStepBeats(SnapChoice::Beat, 0.0, none, 4, 4) == Approx(1.0));
    CHECK(nudgeStepBeats(SnapChoice::Quarter, 0.0, none, 4, 4) == Approx(0.25));
    CHECK(nudgeStepBeats(SnapChoice::Eighth, 0.0, none, 4, 4) == Approx(0.125));
    CHECK(nudgeStepBeats(SnapChoice::Sixteenth, 0.0, none, 4, 4) == Approx(0.0625));
    CHECK(nudgeStepBeats(SnapChoice::Triplet, 0.0, none, 4, 4) == Approx(1.0 / 3.0));
    // Before F59 these three all moved a whole beat.
    CHECK(nudgeStepBeats(SnapChoice::Off, 0.0, none, 4, 4) == Approx(0.0625));
}

TEST_CASE("F59 s1: bar snap follows the time signature", "[f59s1][grid]") {
    TimeSignatureMap none;
    CHECK(snapToEditGrid(4.4, SnapChoice::Bar, none, 3, 4) == Approx(3.0));  // 3/4: bars at 0,3,6
    CHECK(snapToEditGrid(4.6, SnapChoice::Bar, none, 3, 4) == Approx(6.0));
    CHECK(snapToEditGrid(4.6, SnapChoice::Bar, none, 6, 8) == Approx(6.0));  // 6/8 = 3 beats
    CHECK(nudgeStepBeats(SnapChoice::Bar, 0.0, none, 6, 8) == Approx(3.0));

    // 4/4 for two bars, then 3/4 from beat 8: bars at 0,4,8,11,14.
    TimeSignatureMap changes;
    changes.events.push_back({"a", 0.0, 4, 4});
    changes.events.push_back({"b", 8.0, 3, 4});
    CHECK(snapToEditGrid(10.6, SnapChoice::Bar, changes, 4, 4) == Approx(11.0));
    CHECK(snapToEditGrid(5.9, SnapChoice::Bar, changes, 4, 4) == Approx(4.0));
    CHECK(nudgeStepBeats(SnapChoice::Bar, 9.0, changes, 4, 4) == Approx(3.0));
}

TEST_CASE("F59 s1: fine grids and Off snap exactly", "[f59s1][grid]") {
    TimeSignatureMap none;
    CHECK(snapToEditGrid(1.30, SnapChoice::Eighth, none, 4, 4) == Approx(1.25));
    CHECK(snapToEditGrid(1.30, SnapChoice::Triplet, none, 4, 4) == Approx(4.0 / 3.0));
    CHECK(snapToEditGrid(1.30, SnapChoice::Off, none, 4, 4) == Approx(1.30));
    CHECK(snapChoiceFromId(99) == SnapChoice::Beat);
}
