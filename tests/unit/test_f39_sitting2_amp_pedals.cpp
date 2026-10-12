#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <engine/AudioEngine.h>
#include <state/EffectMetadata.h>
#include <state/CommandVocabulary.h>
#include <state/StateModels.h>
#include <cmath>
#include <vector>

#include "TestAudioMeasurements.h"

using namespace MusiqueBox;

// Helper to generate a 440 Hz sine wave buffer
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

// F39c s1: this measurement used to live here as a static, so the next proof
// that needed it would have had to copy it. It is in TestAudioMeasurements.h
// now, and this alias keeps every call site below exactly as it was.
using MusiqueBox::TestMeasure::harmonicDistortionRatio;
static float computeHarmonicDistortionRatio(const juce::AudioBuffer<float>& buffer, double sampleRate, float fundamentalFreq) {
    return harmonicDistortionRatio(buffer, sampleRate, fundamentalFreq);
}

TEST_CASE("F39 Sitting 2: AmpSimulator THD Distortion & Level Staging", "[f39][f39_sitting2][amp]") {
    double sampleRate = 44100.0;
    int numSamples = 44100; // 1 second
    float fundamentalFreq = 440.0f;

    AmpSimulator amp;
    amp.prepare(sampleRate);

    SECTION("Clean Guitar Fixture vs High Gain Distortion") {
        // Clean sine wave input
        auto inputClean = generateSineWaveBuffer(sampleRate, fundamentalFreq, 0.4f, numSamples);

        // Process with clean_fingerpicking preset
        auto cleanBuf = inputClean;
        juce::dsp::AudioBlock<float> cleanBlock(cleanBuf);
        juce::dsp::ProcessContextReplacing<float> cleanCtx(cleanBlock);
        // gain=1.5, bass=1.0, mid=0.0, treble=2.0, presence=1.0, master=1.0, cabSim=1.0
        amp.reset();
        amp.process(cleanCtx, 1.5f, 1.0f, 0.0f, 2.0f, 1.0f, 1.0f, 1.0f);

        float cleanTHD = computeHarmonicDistortionRatio(cleanBuf, sampleRate, fundamentalFreq);

        // Process with high_gain_metal preset
        auto metalBuf = inputClean;
        juce::dsp::AudioBlock<float> metalBlock(metalBuf);
        juce::dsp::ProcessContextReplacing<float> metalCtx(metalBlock);
        // gain=9.5, bass=4.0, mid=-4.0, treble=5.0, presence=4.0, master=0.8, cabSim=1.0
        amp.reset();
        amp.process(metalCtx, 9.5f, 4.0f, -4.0f, 5.0f, 4.0f, 0.8f, 1.0f);

        float metalTHD = computeHarmonicDistortionRatio(metalBuf, sampleRate, fundamentalFreq);

        // Assert harmonic distortion rises significantly under high gain
        REQUIRE(metalTHD > cleanTHD + 0.10f);
        REQUIRE(metalTHD >= 0.15f);

        // Assert output level stays within safe normalized window across gain settings
        float cleanPeak = 0.0f, metalPeak = 0.0f;
        for (int i = 0; i < numSamples; ++i) {
            cleanPeak = std::max(cleanPeak, std::abs(cleanBuf.getSample(0, i)));
            metalPeak = std::max(metalPeak, std::abs(metalBuf.getSample(0, i)));
        }

        REQUIRE(cleanPeak >= 0.1f);
        REQUIRE(cleanPeak <= 1.8f);
        REQUIRE(metalPeak >= 0.1f);
        REQUIRE(metalPeak <= 1.8f);
    }

    SECTION("Amp presets are data, loaded through the channel-strip parser") {
        InsertEffect cleanFx;
        REQUIRE(loadSingleInsertPreset(juce::File("assets/channel_strips/effect_amp_clean_fingerpicking.json"), cleanFx));
        REQUIRE(cleanFx.type == EffectType::AmpSim);
        REQUIRE(cleanFx.parameters.at("gain") == 1.5f);
        REQUIRE(cleanFx.parameters.at("cab_sim") == 1.0f);

        InsertEffect metalFx;
        REQUIRE(loadSingleInsertPreset(juce::File("assets/channel_strips/effect_amp_high_gain_metal.json"), metalFx));
        REQUIRE(metalFx.type == EffectType::AmpSim);
        REQUIRE(metalFx.parameters.at("gain") == 9.5f);
        REQUIRE(metalFx.parameters.at("mid") == -4.0f);
    }
}

TEST_CASE("F39 Sitting 2: Pedalboard Suite", "[f39][f39_sitting2][pedals]") {
    double sampleRate = 44100.0;
    int numSamples = 22050; // 0.5s

    Pedalboard pedals;
    pedals.prepare(sampleRate);

    SECTION("Noise Gate Attenuates Below Threshold") {
        PedalboardParams params;
        params.gateEnable = 1.0f;
        params.gateThreshold = -40.0f; // threshold ~0.01 linear
        params.gateRelease = 20.0f;

        // Quiet signal below threshold
        auto quietBuf = generateSineWaveBuffer(sampleRate, 440.0f, 0.001f, numSamples);
        juce::dsp::AudioBlock<float> quietBlock(quietBuf);
        juce::dsp::ProcessContextReplacing<float> quietCtx(quietBlock);

        pedals.reset();
        pedals.process(quietCtx, params);

        float quietPeak = 0.0f;
        for (int i = 5000; i < numSamples; ++i) {
            quietPeak = std::max(quietPeak, std::abs(quietBuf.getSample(0, i)));
        }
        REQUIRE(quietPeak < 0.0005f); // Noise gate silenced signal

        // Loud signal above threshold
        auto loudBuf = generateSineWaveBuffer(sampleRate, 440.0f, 0.5f, numSamples);
        juce::dsp::AudioBlock<float> loudBlock(loudBuf);
        juce::dsp::ProcessContextReplacing<float> loudCtx(loudBlock);

        pedals.reset();
        pedals.process(loudCtx, params);

        float loudPeak = 0.0f;
        for (int i = 5000; i < numSamples; ++i) {
            loudPeak = std::max(loudPeak, std::abs(loudBuf.getSample(0, i)));
        }
        REQUIRE(loudPeak > 0.3f); // Pass through cleanly
    }

    SECTION("Overdrive and Fuzz Modulation Effects") {
        PedalboardParams odParams;
        odParams.overdriveEnable = 1.0f;
        odParams.overdriveDrive = 8.0f;
        odParams.overdriveLevel = 1.0f;

        auto inputBuf = generateSineWaveBuffer(sampleRate, 440.0f, 0.4f, numSamples);
        auto odBuf = inputBuf;
        juce::dsp::AudioBlock<float> odBlock(odBuf);
        juce::dsp::ProcessContextReplacing<float> odCtx(odBlock);

        pedals.reset();
        pedals.process(odCtx, odParams);

        float odTHD = computeHarmonicDistortionRatio(odBuf, sampleRate, 440.0f);
        REQUIRE(odTHD > 0.05f);

        PedalboardParams tremParams;
        tremParams.tremoloEnable = 1.0f;
        tremParams.tremoloRate = 5.0f;
        tremParams.tremoloDepth = 0.8f;

        auto tremBuf = inputBuf;
        juce::dsp::AudioBlock<float> tremBlock(tremBuf);
        juce::dsp::ProcessContextReplacing<float> tremCtx(tremBlock);

        pedals.reset();
        pedals.process(tremCtx, tremParams);

        // Check amplitude modulation across the buffer
        float minAmp = 1.0f, maxAmp = 0.0f;
        for (int i = 0; i < numSamples; ++i) {
            float s = std::abs(tremBuf.getSample(0, i));
            minAmp = std::min(minAmp, s);
            maxAmp = std::max(maxAmp, s);
        }
        REQUIRE(maxAmp > minAmp + 0.2f);
    }
}
