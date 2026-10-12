#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <engine/AudioEngine.h>
#include <state/EffectMetadata.h>
#include <state/StateModels.h>
#include <cmath>
#include <vector>
#include "TestAudioMeasurements.h"

using namespace MusiqueBox;

// Helper to generate a sine wave buffer
static juce::AudioBuffer<float> generateSineWaveBuffer(double sampleRate, float frequency, float amplitude, int numSamples) {
    juce::AudioBuffer<float> buffer(2, numSamples);
    float* left = buffer.getWritePointer(0);
    float* right = buffer.getWritePointer(1);
    double phaseInc = 2.0 * juce::MathConstants<double>::pi * frequency / sampleRate;
    for (int i = 0; i < numSamples; ++i) {
        float sample = amplitude * std::sin(static_cast<double>(i) * phaseInc);
        left[i] = sample;
        right[i] = sample;
    }
    return buffer;
}

TEST_CASE("F39 Sitting 3: Noise Gate Measurement Proof", "[f39][f39_sitting3][gate]") {
    double sampleRate = 44100.0;
    int numSamples = 22050; // 0.5s

    SimpleNoiseGate gate;
    gate.prepare(sampleRate);

    // Feed signal below threshold (-40dB ~ 0.01f)
    auto quietBuf = generateSineWaveBuffer(sampleRate, 440.0f, 0.001f, numSamples);
    juce::dsp::AudioBlock<float> block(quietBuf);
    juce::dsp::ProcessContextReplacing<float> ctx(block);

    gate.reset();
    gate.process(ctx, -40.0f, 50.0f); // -40dB threshold, 50ms release

    // Assert gate closed and attenuated signal below threshold
    float maxLevel = 0.0f;
    for (int i = 5000; i < numSamples; ++i) {
        maxLevel = std::max(maxLevel, std::abs(quietBuf.getSample(0, i)));
    }
    REQUIRE(maxLevel < 0.0001f);
}

TEST_CASE("F39 Sitting 3: De-Esser High Frequency Reduction Proof", "[f39][f39_sitting3][deesser]") {
    double sampleRate = 44100.0;
    int numSamples = 22050; // 0.5s

    SimpleDeEsser deEsser;
    deEsser.prepare(sampleRate);

    // High frequency sibilance burst (7000 Hz tone, amplitude 0.8f)
    auto hfBuf = generateSineWaveBuffer(sampleRate, 7000.0f, 0.8f, numSamples);
    juce::dsp::AudioBlock<float> hfBlock(hfBuf);
    juce::dsp::ProcessContextReplacing<float> hfCtx(hfBlock);

    deEsser.reset();
    deEsser.process(hfCtx, 6500.0f, -20.0f, 75.0f); // 6.5kHz center, -20dB threshold, 75% reduction

    float hfPeak = 0.0f;
    for (int i = 5000; i < numSamples; ++i) {
        hfPeak = std::max(hfPeak, std::abs(hfBuf.getSample(0, i)));
    }

    // Low frequency tone (200 Hz tone, amplitude 0.8f)
    auto lfBuf = generateSineWaveBuffer(sampleRate, 200.0f, 0.8f, numSamples);
    juce::dsp::AudioBlock<float> lfBlock(lfBuf);
    juce::dsp::ProcessContextReplacing<float> lfCtx(lfBlock);

    deEsser.reset();
    deEsser.process(lfCtx, 6500.0f, -20.0f, 75.0f);

    float lfPeak = 0.0f;
    for (int i = 5000; i < numSamples; ++i) {
        lfPeak = std::max(lfPeak, std::abs(lfBuf.getSample(0, i)));
    }

    // Assert de-esser attenuates 7kHz sibilance burst while leaving 200Hz tone untouched
    REQUIRE(hfPeak < 0.50f);
    REQUIRE(lfPeak > 0.70f);
}

TEST_CASE("F39 Sitting 3: Saturation & Stereo Width & Modulation Delay Proof", "[f39][f39_sitting3][suite]") {
    double sampleRate = 44100.0;
    int numSamples = 22050;

    SECTION("Saturation Drive & Mix") {
        SimpleSaturation sat;
        sat.prepare(sampleRate);

        auto buf = generateSineWaveBuffer(sampleRate, 440.0f, 0.5f, numSamples);
        juce::dsp::AudioBlock<float> block(buf);
        juce::dsp::ProcessContextReplacing<float> ctx(block);

        sat.reset();
        sat.process(ctx, 5.0f, 2.0f, 1.0f);

        const float distortion = TestMeasure::harmonicDistortionRatio(buf, sampleRate, 440.0f);
        REQUIRE(distortion > 0.20f);
    }

    SECTION("Stereo Width Control") {
        SimpleStereoWidth width;
        width.prepare(sampleRate);

        juce::AudioBuffer<float> buf(2, numSamples);
        float drySide = 0.0f;
        for (int i = 0; i < numSamples; ++i) {
            const float left = std::sin(2.0 * juce::MathConstants<double>::pi * 220.0 * i / sampleRate);
            const float right = std::cos(2.0 * juce::MathConstants<double>::pi * 330.0 * i / sampleRate);
            buf.setSample(0, i, left); buf.setSample(1, i, right);
            drySide += std::abs(left - right);
        }

        juce::dsp::AudioBlock<float> block(buf);
        juce::dsp::ProcessContextReplacing<float> ctx(block);

        width.reset();
        width.process(ctx, 0.0f); // 0% width -> mono

        float wetSide = 0.0f;
        for (int i = 0; i < numSamples; ++i) wetSide += std::abs(buf.getSample(0, i) - buf.getSample(1, i));
        REQUIRE(drySide / numSamples > 0.5f);
        REQUIRE(wetSide / numSamples < 1.0e-5f);
    }

    SECTION("Modulation Delay Execution") {
        SimpleModulationDelay modDelay;
        modDelay.prepare(sampleRate);

        auto buf = generateSineWaveBuffer(sampleRate, 440.0f, 0.5f, numSamples);
        auto dry = buf;
        juce::dsp::AudioBlock<float> block(buf);
        juce::dsp::ProcessContextReplacing<float> ctx(block);

        modDelay.reset();
        modDelay.process(ctx, 100.0f, 2.0f, 5.0f, 0.4f, 0.5f);

        double difference = 0.0;
        for (int i = 5000; i < numSamples; ++i) difference += std::abs(buf.getSample(0, i) - dry.getSample(0, i));
        REQUIRE(difference / (numSamples - 5000) > 0.05);
    }
}
