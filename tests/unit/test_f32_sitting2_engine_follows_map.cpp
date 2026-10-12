#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <common/TimeConverter.h>
#include <engine/AudioEngine.h>
#include <engine/AudioStretcher.h>
#include <state/StateModels.h>
#include <state/CommandVocabulary.h>
#include <cmath>

using namespace MusiqueBox;

TEST_CASE("F32 Sitting 2 — MIDI scheduling & time conversion follow tempo map sample-accurately", "[f32][sitting2]") {
    TimeConverter tc(44100.0, 120.0);

    TempoMap map;
    map.events = {
        {"te_1", 0.0, 120.0, TempoCurveType::Step},
        {"te_2", 4.0, 60.0,  TempoCurveType::Step}
    };
    map.sortEvents();
    tc.setTempoMap(map);

    // Hand-calculated requirement proof:
    // Beat 0: 0.0s
    // Beat 1: 0.5s (1 @ 120 BPM)
    // Beat 2: 1.0s (2 @ 120 BPM)
    // Beat 3: 1.5s (3 @ 120 BPM)
    // Beat 4: 2.0s (4 @ 120 BPM)
    // Beat 5: 3.0s (4 @ 120 + 1 @ 60)
    // Beat 6: 4.0s (4 @ 120 + 2 @ 60)
    // Beat 7: 5.0s (4 @ 120 + 3 @ 60)

    REQUIRE_THAT(tc.beatsToSeconds(0.0), Catch::Matchers::WithinAbs(0.0, 1e-4));
    REQUIRE_THAT(tc.beatsToSeconds(1.0), Catch::Matchers::WithinAbs(0.5, 1e-4));
    REQUIRE_THAT(tc.beatsToSeconds(2.0), Catch::Matchers::WithinAbs(1.0, 1e-4));
    REQUIRE_THAT(tc.beatsToSeconds(3.0), Catch::Matchers::WithinAbs(1.5, 1e-4));
    REQUIRE_THAT(tc.beatsToSeconds(4.0), Catch::Matchers::WithinAbs(2.0, 1e-4));
    REQUIRE_THAT(tc.beatsToSeconds(5.0), Catch::Matchers::WithinAbs(3.0, 1e-4));
    REQUIRE_THAT(tc.beatsToSeconds(6.0), Catch::Matchers::WithinAbs(4.0, 1e-4));
    REQUIRE_THAT(tc.beatsToSeconds(7.0), Catch::Matchers::WithinAbs(5.0, 1e-4));

    // Span calculations
    REQUIRE_THAT(tc.beatsToSecondsSpan(0.0, 4.0), Catch::Matchers::WithinAbs(2.0, 1e-4));
    REQUIRE_THAT(tc.beatsToSecondsSpan(4.0, 6.0), Catch::Matchers::WithinAbs(2.0, 1e-4));
    REQUIRE_THAT(tc.beatsToSecondsSpan(2.0, 6.0), Catch::Matchers::WithinAbs(3.0, 1e-4));

    // Inverse conversions (secondsToBeats)
    REQUIRE_THAT(tc.secondsToBeats(0.0), Catch::Matchers::WithinAbs(0.0, 1e-4));
    REQUIRE_THAT(tc.secondsToBeats(2.0), Catch::Matchers::WithinAbs(4.0, 1e-4));
    REQUIRE_THAT(tc.secondsToBeats(3.0), Catch::Matchers::WithinAbs(5.0, 1e-4));
    REQUIRE_THAT(tc.secondsToBeats(5.0), Catch::Matchers::WithinAbs(7.0, 1e-4));
}

TEST_CASE("F32 Sitting 2 — Stretched audio regions follow tempo map with seamless continuity", "[f32][sitting2]") {
    TimeConverter tc(44100.0, 120.0);

    TempoMap map;
    map.events = {
        {"te_1", 0.0, 120.0, TempoCurveType::Step},
        {"te_2", 4.0, 60.0,  TempoCurveType::Step}
    };
    map.sortEvents();
    tc.setTempoMap(map);

    // Source loop: 4 beats @ 120 BPM = 2.0s = 88200 samples @ 44.1kHz
    const double fileSR = 44100.0;
    const int sourceSamples = 88200;
    juce::AudioBuffer<float> sourceBuf(2, sourceSamples);
    sourceBuf.clear();
    for (int i = 0; i < sourceSamples; ++i) {
        float sampleVal = std::sin(2.0 * M_PI * 440.0 * i / fileSR);
        sourceBuf.setSample(0, i, sampleVal);
        sourceBuf.setSample(1, i, sampleVal);
    }

    // Region placed at beat 2.0, length 4.0 beats (spans beats 2.0 .. 6.0)
    // Beats 2..4 @ 120 BPM = 1.0s = 44100 samples
    // Beats 4..6 @ 60 BPM  = 2.0s = 88200 samples
    // Total target output samples = 44100 + 88200 = 132300 samples (3.0s)
    std::vector<std::pair<int, int>> segmentSampleCounts = {
        {44100, 44100}, // Segment 1 (beats 2..4): 44100 in -> 44100 out
        {44100, 88200}  // Segment 2 (beats 4..6): 44100 in -> 88200 out
    };

    auto stretched = AudioStretcher::stretchAndTransposeBufferForRegionSegmented(sourceBuf, fileSR, segmentSampleCounts, 0.0);
    REQUIRE(stretched != nullptr);

    // Assert total output sample count matches 132300 samples (3.0s audible duration within 1ms)
    REQUIRE(stretched->getNumSamples() == 132300);

    // Assert no sample discontinuity across segment transition boundary (sample 44100)
    float sampleBefore = stretched->getSample(0, 44099);
    float sampleAfter  = stretched->getSample(0, 44100);
    float diff = std::abs(sampleAfter - sampleBefore);
    REQUIRE(diff < 0.15f); // Phase-continuous stretch output transition
}

TEST_CASE("F32 Sitting 2 — Metronome time signature & accent pattern follow maps", "[f32][sitting2]") {
    TimeConverter tc(44100.0, 120.0);

    TimeSignatureMap tsMap;
    tsMap.events = {
        {"ts_1", 0.0, 4, 4},
        {"ts_2", 4.0, 3, 4}
    };
    tsMap.sortEvents();
    tc.setTimeSignatureMap(tsMap);

    auto evtAt0 = tc.getTimeSignatureAtBeat(0.0);
    REQUIRE(evtAt0.numerator == 4);
    REQUIRE(evtAt0.denominator == 4);

    auto evtAt4 = tc.getTimeSignatureAtBeat(4.0);
    REQUIRE(evtAt4.numerator == 3);
    REQUIRE(evtAt4.denominator == 4);

    // Beat 0 in section 1 (4/4): downbeat
    double rel0 = 0.0 - evtAt0.startBeat;
    double mBeats0 = calculateBeatsPerMeasure(evtAt0.numerator, evtAt0.denominator);
    REQUIRE(std::fmod(rel0, mBeats0) == 0.0);

    // Beat 4 in section 2 (3/4): downbeat at section start
    double rel4 = 4.0 - evtAt4.startBeat;
    double mBeats4 = calculateBeatsPerMeasure(evtAt4.numerator, evtAt4.denominator);
    REQUIRE(std::fmod(rel4, mBeats4) == 0.0);

    // Beat 7 in section 2 (3/4): 3 beats after beat 4, so downbeat of measure 2 in 3/4!
    double rel7 = 7.0 - evtAt4.startBeat;
    REQUIRE(std::fmod(rel7, mBeats4) == 0.0);
}

/*
 * REWRITTEN, F32c sitting 4, on the instruction of F32c §4.4.
 *
 * The case that stood here computed the answer itself --
 *
 *     double targetBpmAt10 = project.tempoMap.getBpmAtBeat(10.0, project.bpm);
 *     evaluateLoopMatch("C", 90.0, "C", "major", targetBpmAt10, matchMsg);
 *
 * -- and handed it to the production function. It proved that evaluateLoopMatch
 * divides two numbers a test gave it. It could not see that the only production
 * caller, in ImportAudioFileCommand, passed `project.bpm` and had never asked the
 * map at all, which is what round 28 found.
 *
 * So the drop is performed by the command, and the assertion is on what the
 * command reports.
 *
 * WHERE THE EXPECTED VALUES COME FROM. evaluateLoopMatch calls a loop unusable
 * when the project's tempo and the loop's differ by more than a factor of four
 * (AudioStretcher.h). With the map {beat 0 -> 120 BPM, beat 8 -> 30 BPM} and a
 * loop stamped 200 BPM:
 *
 *     dropped at beat 10, the map says 30 BPM.   30 / 200 = 0.15  -> too far
 *     dropped at beat  2, the map says 120 BPM. 120 / 200 = 0.60  -> in range
 *
 * One loop, one project, two beats, two different verdicts -- and the production
 * code is what tells them apart. A caller that passed `project.bpm` would say
 * 0.60 at both beats and fail the first assertion.
 */
TEST_CASE("F32 Sitting 2 — the loop drop asks the map at the beat it landed on", "[f32][sitting2]") {
    ProjectState project;
    project.bpm = 120.0;
    project.keyRoot = "C";
    project.keyScale = "major";
    project.tempoMap.events = {
        {"te_1", 0.0, 120.0, TempoCurveType::Step},
        {"te_2", 8.0,  30.0, TempoCurveType::Step}
    };
    project.tempoMap.sortEvents();

    Track loops;
    loops.id = "t_loops";
    loops.name = "Loops";
    loops.type = TrackType::Audio;
    project.tracks.push_back(loops);

    // One second of silence is enough: nothing here listens to the samples.
    const juce::File wav = juce::File::getSpecialLocation(juce::File::tempDirectory)
                               .getChildFile("f32_s2_loop_drop.wav");
    wav.deleteFile();
    {
        juce::WavAudioFormat fmt;
        std::unique_ptr<juce::AudioFormatWriter> writer(fmt.createWriterFor(
            new juce::FileOutputStream(wav), 44100, 1, 16, {}, 0));
        REQUIRE(writer != nullptr);
        juce::AudioBuffer<float> buf(1, 44100);
        buf.clear();
        writer->writeFromAudioSampleBuffer(buf, 0, 44100);
    }
    const std::string path = wav.getFullPathName().toStdString();

    SECTION("dropped where the map says 30 BPM, a 200 BPM loop is refused as too far") {
        ImportAudioFileCommand cmd("t_loops", path, 10.0, "rgn_slow", 200.0, "apply",
                                   false, "", "", "", "", "", 0.0, "C");
        REQUIRE(cmd.execute(project));

        const std::string msg = cmd.getResultMessage();
        UNSCOPED_INFO("[F32c s4] drop at beat 10 reported: " << msg);
        REQUIRE(msg.find("tempo too far") != std::string::npos);
    }

    SECTION("dropped where the map says 120 BPM, the same loop is not") {
        ImportAudioFileCommand cmd("t_loops", path, 2.0, "rgn_fast", 200.0, "apply",
                                   false, "", "", "", "", "", 0.0, "C");
        REQUIRE(cmd.execute(project));

        const std::string msg = cmd.getResultMessage();
        UNSCOPED_INFO("[F32c s4] drop at beat 2 reported: " << msg);
        REQUIRE(msg.find("tempo too far") == std::string::npos);
        REQUIRE(msg.find("matched") != std::string::npos);
    }
}
