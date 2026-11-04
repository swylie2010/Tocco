#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include "engine/AudioMeasurements.h"
#include <juce_audio_basics/juce_audio_basics.h>
#include <cmath>

using namespace MusiqueBox;

TEST_CASE("F26 Sitting 2 - AudioMeasurements peak, silence, clipping, duration, and spectral flatness", "[f26]") {
    const double sampleRate = 44100.0;
    const int numSamples = static_cast<int>(2.0 * sampleRate); // 2.0 seconds

    SECTION("Sine wave at -6 dBFS measures peak -6.0 dBFS +- 0.2 dBFS and 2.0s duration") {
        juce::AudioBuffer<float> buf(2, numSamples);
        buf.clear();

        float amp = std::pow(10.0f, -6.0f / 20.0f); // ~0.501187
        for (int i = 0; i < numSamples; ++i) {
            float val = amp * std::sin(2.0 * juce::MathConstants<double>::pi * 440.0 * i / sampleRate);
            buf.setSample(0, i, val);
            buf.setSample(1, i, val);
        }

        AudioMeasurements m = AudioMeasurementCalculator::compute(buf, sampleRate, 4.0);

        REQUIRE_FALSE(m.silent);
        REQUIRE_THAT(m.peakDbFS, Catch::Matchers::WithinAbs(-6.0f, 0.2f));
        REQUIRE(m.durationSamples == numSamples);
        REQUIRE_THAT(m.durationSeconds, Catch::Matchers::WithinAbs(2.0, 0.001));
        REQUIRE(m.clippingCount == 0);
        REQUIRE_FALSE(m.unpitched);
        REQUIRE_THAT(m.pitchHz, Catch::Matchers::WithinAbs(440.0f, 15.0f));
    }

    SECTION("Silent buffer reports silent: true and peak <= -90 dBFS") {
        juce::AudioBuffer<float> buf(2, numSamples);
        buf.clear();

        AudioMeasurements m = AudioMeasurementCalculator::compute(buf, sampleRate, 4.0);

        REQUIRE(m.silent);
        REQUIRE(m.peakDbFS <= -90.0f);
        REQUIRE(m.clippingCount == 0);
        REQUIRE(m.unpitched);
        REQUIRE(m.tonalCentre == "Unpitched");
    }

    SECTION("Buffer with 3 pinned samples reports clippingCount == 3") {
        juce::AudioBuffer<float> buf(1, numSamples);
        buf.clear();
        buf.setSample(0, 100, 1.0f);
        buf.setSample(0, 200, -1.05f);
        buf.setSample(0, 300, 1.0f);

        AudioMeasurements m = AudioMeasurementCalculator::compute(buf, sampleRate, 4.0);

        REQUIRE(m.clippingCount == 3);
    }

    SECTION("Spectral flatness separates pure sine wave from multi-harmonic drum/noise signal") {
        juce::AudioBuffer<float> sineBuf(1, numSamples);
        sineBuf.clear();
        for (int i = 0; i < numSamples; ++i) {
            float val = 0.5f * std::sin(2.0 * juce::MathConstants<double>::pi * 440.0 * i / sampleRate);
            sineBuf.setSample(0, i, val);
        }

        juce::AudioBuffer<float> noiseBuf(1, numSamples);
        noiseBuf.clear();
        juce::Random rng(12345);
        for (int i = 0; i < numSamples; ++i) {
            float val = 0.5f * (rng.nextFloat() * 2.0f - 1.0f); // White noise / multi-harmonic
            noiseBuf.setSample(0, i, val);
        }

        AudioMeasurements mSine = AudioMeasurementCalculator::compute(sineBuf, sampleRate, 4.0);
        AudioMeasurements mNoise = AudioMeasurementCalculator::compute(noiseBuf, sampleRate, 4.0);

        REQUIRE(mSine.spectralFlatness < 0.05f);
        REQUIRE(mNoise.spectralFlatness > 0.10f);
        REQUIRE((mNoise.spectralFlatness - mSine.spectralFlatness) > 0.05f);
    }

    SECTION("Description string formats factual measurements clearly") {
        juce::AudioBuffer<float> buf(2, numSamples);
        buf.clear();
        float amp = std::pow(10.0f, -6.0f / 20.0f);
        for (int i = 0; i < numSamples; ++i) {
            float val = amp * std::sin(2.0 * juce::MathConstants<double>::pi * 440.0 * i / sampleRate);
            buf.setSample(0, i, val);
            buf.setSample(1, i, val);
        }

        AudioMeasurements m = AudioMeasurementCalculator::compute(buf, sampleRate, 4.0);
        std::string desc = m.describe(0.0, 4.0, "t_synth");

        REQUIRE(desc.find("beats 0.0-4.0 (t_synth)") != std::string::npos);
        REQUIRE(desc.find("peak -6.0 dBFS") != std::string::npos);
        REQUIRE(desc.find("0 clipped samples") != std::string::npos);
    }
}
