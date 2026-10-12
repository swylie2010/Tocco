#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>
#include <state/TempoMap.h>
#include <common/TimeConverter.h>
#include <shadow/ShadowState.h>

using namespace MusiqueBox;
using Catch::Approx;

/*
 * NOTE, R25 sitting 2. The "Zero Allocation RT Verification During Playback"
 * case that stood here is DELETED, not amended, on the spec's instruction.
 *
 * It ran an AudioEngine with no tracks, no regions, no inserts, no plugins, no
 * recording, no cycle and no reference track, rendered 100 blocks, and reported
 * clean. Every path that can violate the real-time rule was skipped, so it could
 * report nothing else. It was cited as evidence that the audio thread was clean.
 *
 * Its replacement is `test_r25s2_a_project_that_resembles_a_song.cpp`, whose
 * fixture is a project with all of those things. On the day it was written that
 * fixture reported 18 violations per block against this one's zero.
 *
 * Amending it was refused for the reason the spec gives: leaving a weaker test
 * beside the real one lets a later session cite the wrong number.
 */

/*
 * STRUCK, F32c sitting 4, on the instruction of F32c §4.5. The case that stood
 * here was called "Corpus Regression & Tempo Monotonicity" and it was neither.
 *
 * It built a three-event map in this test body -- no corpus, no project file, no
 * render -- and asserted two things: that beatsToSeconds is monotonic, and that
 * beats -> seconds -> beats round-trips. No tempo map with positive BPM can
 * violate either. The BPM range is clamped to 10..999 at every entry point, so
 * the case could not have gone red for any defect the milestone exists to catch,
 * and it was cited as corpus regression coverage while the transport was
 * counting every block from beat 0.
 *
 * It is DELETED rather than amended, for the reason R25 sitting 2 gives at the
 * top of this file: leaving a weaker case beside the real one lets a later
 * session cite the wrong number.
 *
 * Its replacement is `tests/unit/test_f32c_sitting4_the_corpus_regresses.cpp`:
 * five real .tocco projects on disk under `tests/fixtures/corpus/`, each loaded
 * through the program's own deserialiser and rendered, twice, under two maps.
 */

TEST_CASE("F32 Sitting 4 - ShadowState Serialization Corpus", "[f32][shadow][serialize]") {
    ProjectState project;
    project.projectTranspose = -5;

    project.tempoMap.events.clear();
    TempoEvent e0; e0.id = "t0"; e0.startBeat = 0.0; e0.bpm = 135.0; e0.curveType = TempoCurveType::Step;
    TempoEvent e1; e1.id = "t1"; e1.startBeat = 16.0; e1.bpm = 170.0; e1.curveType = TempoCurveType::LinearRamp;
    project.tempoMap.events.push_back(e0);
    project.tempoMap.events.push_back(e1);

    project.timeSignatureMap.events.clear();
    TimeSignatureEvent ts0; ts0.id = "ts0"; ts0.startBeat = 0.0; ts0.numerator = 4; ts0.denominator = 4;
    TimeSignatureEvent ts1; ts1.id = "ts1"; ts1.startBeat = 12.0; ts1.numerator = 7; ts1.denominator = 8;
    project.timeSignatureMap.events.push_back(ts0);
    project.timeSignatureMap.events.push_back(ts1);

    // Serialize
    std::string jsonString = serializeProject(project, 0.0, false);
    REQUIRE_FALSE(jsonString.empty());

    // Deserialize
    ProjectState restoredProject;
    bool ok = deserializeProject(jsonString, restoredProject);
    REQUIRE(ok);

    REQUIRE(restoredProject.projectTranspose == -5);
    REQUIRE(restoredProject.tempoMap.events.size() == 2);
    REQUIRE(restoredProject.tempoMap.events[1].startBeat == 16.0);
    REQUIRE(restoredProject.tempoMap.events[1].bpm == 170.0);
    REQUIRE(restoredProject.tempoMap.events[1].curveType == TempoCurveType::LinearRamp);

    REQUIRE(restoredProject.timeSignatureMap.events.size() == 2);
    REQUIRE(restoredProject.timeSignatureMap.events[1].startBeat == 12.0);
    REQUIRE(restoredProject.timeSignatureMap.events[1].numerator == 7);
    REQUIRE(restoredProject.timeSignatureMap.events[1].denominator == 8);
}

