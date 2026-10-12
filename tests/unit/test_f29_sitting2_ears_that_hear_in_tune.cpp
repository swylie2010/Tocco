/**
 * test_f29_sitting2_ears_that_hear_in_tune.cpp
 * F29 Sitting 2: Right about what it heard
 */
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include "engine/AudioMeasurements.h"
#include "engine/LoopContentDetector.h"
#include "state/CommandVocabulary.h"
#include "theory/MusicTheory.h"
#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_core/juce_core.h>
#include <cmath>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

using namespace MusiqueBox;

TEST_CASE("F29 Sitting 2 - Equal measure A3 and A4 pitch class", "[f29_sitting2]") {
    // A3 (220 Hz) and A4 (440 Hz) in equal measure
    const int sampleRate = 44100;
    const int numSamples = 44100 * 2; // 2 seconds
    juce::AudioBuffer<float> buf(1, numSamples);
    float* ptr = buf.getWritePointer(0);

    for (int i = 0; i < numSamples; ++i) {
        float t = static_cast<float>(i) / sampleRate;
        float a3 = 0.5f * std::sin(2.0f * static_cast<float>(M_PI) * 220.0f * t);
        float a4 = 0.5f * std::sin(2.0f * static_cast<float>(M_PI) * 440.0f * t);
        ptr[i] = a3 + a4;
    }

    AudioMeasurements m = AudioMeasurementCalculator::compute(buf, sampleRate, 4.0);
    // Requirement: tonal_centre must report "A", not E4 (330 Hz arithmetic mean)
    REQUIRE(m.tonalCentre == "A");
    REQUIRE_FALSE(m.unpitched);
    REQUIRE(m.pitchConfidence > 0.60f);
}

TEST_CASE("F29 Sitting 2 - C major with passing F# pitch class", "[f29_sitting2]") {
    const int sampleRate = 44100;
    const int numSamples = 44100 * 2;
    juce::AudioBuffer<float> buf(1, numSamples);
    float* ptr = buf.getWritePointer(0);

    // Render C major chord (C4=261.63 Hz, E4=329.63 Hz, G4=392.00 Hz) with short F# passing tone (369.99 Hz)
    for (int i = 0; i < numSamples; ++i) {
        float t = static_cast<float>(i) / sampleRate;
        float c4 = 0.4f * std::sin(2.0f * static_cast<float>(M_PI) * 261.63f * t);
        float e4 = 0.3f * std::sin(2.0f * static_cast<float>(M_PI) * 329.63f * t);
        float g4 = 0.3f * std::sin(2.0f * static_cast<float>(M_PI) * 392.00f * t);
        float fSharp = (i > numSamples * 0.8) ? 0.2f * std::sin(2.0f * static_cast<float>(M_PI) * 369.99f * t) : 0.0f;
        ptr[i] = c4 + e4 + g4 + fSharp;
    }

    AudioMeasurements m = AudioMeasurementCalculator::compute(buf, sampleRate, 4.0);
    REQUIRE(m.tonalCentre == "C");
    REQUIRE_FALSE(m.unpitched);
}

TEST_CASE("F29 Sitting 2 - Low pitch confidence treats pitch expectation as unknown", "[f29_sitting2]") {
    // Generate noise / drum-like unpitched signal
    const int sampleRate = 44100;
    const int numSamples = 44100 * 2;
    juce::AudioBuffer<float> buf(1, numSamples);
    float* ptr = buf.getWritePointer(0);

    juce::Random rnd(12345);
    for (int i = 0; i < numSamples; ++i) {
        ptr[i] = (rnd.nextFloat() * 2.0f - 1.0f) * 0.3f;
    }

    AudioMeasurements m = AudioMeasurementCalculator::compute(buf, sampleRate, 4.0);
    REQUIRE(m.confidenceLow);

    ProjectState project;
    project.bpm = 120.0;
    Track trk;
    trk.id = "trk_noise";
    trk.name = "Noise Track";
    Region reg;
    reg.startBeat = 0.0;
    reg.lengthBeats = 4.0;
    trk.regions.push_back(reg);
    project.tracks.push_back(trk);

    RangeExpectation exp;
    exp.expectedTonalCentre = "C";

    VerifyRangeCommand cmd(0.0, 4.0, exp);
    bool ok = cmd.execute(project);
    REQUIRE(ok);

    const auto& res = cmd.getResult();
    // Low confidence must be marked unknown rather than unmet/failed
    REQUIRE_FALSE(res.expectationsUnknown.empty());
    REQUIRE(res.expectationsUnmet.empty());
}

TEST_CASE("F29 Sitting 2 - Current loop detector flags a pure tone", "[f29_sitting2]") {
    juce::File rootDir = juce::File::getCurrentWorkingDirectory();
    juce::File pureToneFile = rootDir.getChildFile("tests/fixtures/loop_corpus/synth_sine_0440hz.wav");
    REQUIRE(pureToneFile.existsAsFile());
    const auto thresholds = LoopContentDetector::loadThresholds();
    REQUIRE(thresholds.loaded);
    const auto verdict = LoopContentDetector::inspect(pureToneFile, thresholds);
    REQUIRE(verdict.verdict == LoopVerdict::Synthesised);
    REQUIRE(verdict.reason.find("prominence") != std::string::npos);
}
