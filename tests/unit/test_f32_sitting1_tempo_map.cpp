#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <state/StateModels.h>
#include <state/CommandVocabulary.h>
#include <shadow/ShadowState.h>
#include <cmath>

TEST_CASE("F32 Sitting 1: Empty TempoMap Fallback", "[f32_sitting1]") {
    MusiqueBox::TempoMap map;
    REQUIRE(map.events.empty());

    // 8 beats @ 120 BPM = 4.0 seconds (hand-calculated requirement)
    double sec120 = map.beatsToSeconds(8.0, 120.0);
    REQUIRE_THAT(sec120, Catch::Matchers::WithinAbs(4.0, 1e-6));

    // 4.0 seconds @ 120 BPM = 8.0 beats
    double beat120 = map.secondsToBeats(4.0, 120.0);
    REQUIRE_THAT(beat120, Catch::Matchers::WithinAbs(8.0, 1e-6));

    // Sample conversions at 44100 Hz: 4.0 seconds = 176400 samples
    double samples = map.beatsToSamples(8.0, 44100.0, 120.0);
    REQUIRE_THAT(samples, Catch::Matchers::WithinAbs(176400.0, 1e-6));
    
    double beatFromSamples = map.samplesToBeats(176400.0, 44100.0, 120.0);
    REQUIRE_THAT(beatFromSamples, Catch::Matchers::WithinAbs(8.0, 1e-6));
}

TEST_CASE("F32 Sitting 1: Step TempoMap Integration Proof (Rule 25)", "[f32_sitting1]") {
    MusiqueBox::TempoMap map;
    // Event 1: beat 0.0 @ 120 BPM
    map.events.push_back({"te_1", 0.0, 120.0, MusiqueBox::TempoCurveType::Step});
    // Event 2: beat 4.0 @ 60 BPM
    map.events.push_back({"te_2", 4.0, 60.0, MusiqueBox::TempoCurveType::Step});
    map.sortEvents();

    // Hand-calculated requirement from spec:
    // 4 beats @ 120 BPM = 2.0s
    // 4 beats @ 60 BPM = 4.0s
    // Total for 8 beats = 6.0s
    double secAtBeat8 = map.beatsToSeconds(8.0);
    REQUIRE_THAT(secAtBeat8, Catch::Matchers::WithinAbs(6.0, 1e-6));

    // Inverse conversion: 6.0s must map back to 8.0 beats
    double beatAtSec6 = map.secondsToBeats(6.0);
    REQUIRE_THAT(beatAtSec6, Catch::Matchers::WithinAbs(8.0, 1e-6));

    // Beat 2.0 (midway first segment) = 1.0s
    REQUIRE_THAT(map.beatsToSeconds(2.0), Catch::Matchers::WithinAbs(1.0, 1e-6));
    
    // Beat 6.0 (midway second segment) = 2.0s (first seg) + 2.0s (half of second seg) = 4.0s
    REQUIRE_THAT(map.beatsToSeconds(6.0), Catch::Matchers::WithinAbs(4.0, 1e-6));
}

TEST_CASE("F32 Sitting 1: Linear Ramp TempoMap Integral Proof (Rule 25)", "[f32_sitting1]") {
    MusiqueBox::TempoMap map;
    // Linear ramp from 120 BPM at beat 0 to 60 BPM at beat 4
    map.events.push_back({"te_1", 0.0, 120.0, MusiqueBox::TempoCurveType::LinearRamp});
    map.events.push_back({"te_2", 4.0, 60.0, MusiqueBox::TempoCurveType::Step});
    map.sortEvents();

    // Integral of 60 / (120 - 15*b) from b=0 to 4:
    // = (60 / -15) * ln(60 / 120) = 4 * ln(2) approx 2.772588722239781
    const double expectedRampSec = 4.0 * std::log(2.0);
    double actualSec = map.beatsToSeconds(4.0);
    REQUIRE_THAT(actualSec, Catch::Matchers::WithinAbs(expectedRampSec, 1e-6));

    // Inverse check: expectedRampSec seconds should yield exactly 4.0 beats
    double actualBeat = map.secondsToBeats(expectedRampSec);
    REQUIRE_THAT(actualBeat, Catch::Matchers::WithinAbs(4.0, 1e-6));

    // BPM interpolation check: at beat 2.0, BPM should be 90.0
    REQUIRE_THAT(map.getBpmAtBeat(2.0), Catch::Matchers::WithinAbs(90.0, 1e-6));
}

TEST_CASE("F32 Sitting 1: Tempo & Time Signature Commands", "[f32_sitting1]") {
    MusiqueBox::ProjectState project;
    MusiqueBox::UndoStack undoStack;

    // Add Tempo Event
    auto addCmd = std::make_unique<MusiqueBox::AddTempoEventCommand>(0.0, 140.0, MusiqueBox::TempoCurveType::LinearRamp);
    REQUIRE(undoStack.executeCommand(std::move(addCmd), project));
    REQUIRE(project.tempoMap.events.size() == 1);
    std::string id1 = project.tempoMap.events[0].id;
    REQUIRE(!id1.empty());
    REQUIRE(project.tempoMap.events[0].bpm == 140.0);

    // Edit Tempo Event
    REQUIRE(undoStack.executeCommand(std::make_unique<MusiqueBox::EditTempoEventCommand>(id1, 0.0, 130.0, MusiqueBox::TempoCurveType::Step), project));
    REQUIRE(project.tempoMap.events[0].bpm == 130.0);

    // Undo Edit
    REQUIRE(undoStack.undo(project));
    REQUIRE(project.tempoMap.events[0].bpm == 140.0);

    // Set Time Signature Event
    REQUIRE(undoStack.executeCommand(std::make_unique<MusiqueBox::SetTimeSignatureEventCommand>(4.0, 3, 4), project));
    REQUIRE(project.timeSignatureMap.events.size() == 1);
    REQUIRE(project.timeSignatureMap.events[0].numerator == 3);

    // Delete Tempo Event
    REQUIRE(undoStack.executeCommand(std::make_unique<MusiqueBox::DeleteTempoEventCommand>(id1), project));
    REQUIRE(project.tempoMap.events.empty());

    // Undo Delete
    REQUIRE(undoStack.undo(project));
    REQUIRE(project.tempoMap.events.size() == 1);
}

TEST_CASE("F32 Sitting 1: Serialization Round-Trip", "[f32_sitting1]") {
    MusiqueBox::ProjectState proj1;
    proj1.tempoMap.events.push_back({"te_1", 0.0, 120.0, MusiqueBox::TempoCurveType::LinearRamp});
    proj1.tempoMap.events.push_back({"te_2", 8.0, 140.0, MusiqueBox::TempoCurveType::Step});
    proj1.timeSignatureMap.events.push_back({"tse_1", 0.0, 4, 4});
    proj1.timeSignatureMap.events.push_back({"tse_2", 16.0, 7, 8});

    std::string json = MusiqueBox::serializeProject(proj1, 0.0, false);
    REQUIRE(!json.empty());

    MusiqueBox::ProjectState proj2;
    REQUIRE(MusiqueBox::deserializeProject(json, proj2));

    REQUIRE(proj2.tempoMap.events.size() == 2);
    REQUIRE(proj2.tempoMap.events[0].id == "te_1");
    REQUIRE(proj2.tempoMap.events[0].bpm == 120.0);
    REQUIRE(proj2.tempoMap.events[0].curveType == MusiqueBox::TempoCurveType::LinearRamp);
    REQUIRE(proj2.tempoMap.events[1].id == "te_2");
    REQUIRE(proj2.tempoMap.events[1].bpm == 140.0);

    REQUIRE(proj2.timeSignatureMap.events.size() == 2);
    REQUIRE(proj2.timeSignatureMap.events[1].numerator == 7);
    REQUIRE(proj2.timeSignatureMap.events[1].denominator == 8);
}
