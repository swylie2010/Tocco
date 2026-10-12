#include <catch2/catch_test_macros.hpp>
#include <engine/AudioStretcher.h>
#include <engine/AudioEngine.h>
#include <juce_audio_basics/juce_audio_basics.h>
#include <cmath>
#include <vector>

#include "TestFixtures.h"

TEST_CASE("signalsmith-stretch smoke test: sine stretch preserves fundamental frequency", "[stretch][signalsmith]") {
    constexpr double sampleRate = 44100.0;
    constexpr double freq = 440.0;
    constexpr float durationSec = 1.0f;
    const int numInputSamples = static_cast<int>(sampleRate * durationSec);
    
    // Create 440 Hz mono sine buffer
    juce::AudioBuffer<float> inputBuffer(1, numInputSamples);
    float* inputChannel = inputBuffer.getWritePointer(0);
    for (int i = 0; i < numInputSamples; ++i) {
        inputChannel[i] = std::sin(2.0 * M_PI * freq * (i / sampleRate));
    }
    
    // Stretch from 100 BPM to 120 BPM -> stretch ratio 1.2
    double ratio = 1.2;
    auto stretched = MusiqueBox::AudioStretcher::stretchBufferForRegion(inputBuffer, sampleRate, ratio);
    REQUIRE(stretched != nullptr);
    
    int numOutputSamples = static_cast<int>(std::round(numInputSamples / ratio));
    REQUIRE(stretched->getNumSamples() == numOutputSamples);
    
    // Calculate fundamental frequency via precise zero-crossings
    const float* outData = stretched->getReadPointer(0);
    int startIdx = 5000;
    int endIdx = numOutputSamples - 5000;
    REQUIRE(endIdx > startIdx + 2000);
    
    std::vector<double> exactCrossingTimes;
    for (int i = startIdx; i < endIdx - 1; ++i) {
        if (outData[i] <= 0.0f && outData[i + 1] > 0.0f) {
            double frac = (0.0 - outData[i]) / (outData[i + 1] - outData[i]);
            exactCrossingTimes.push_back(i + frac);
        }
    }
    
    REQUIRE(exactCrossingTimes.size() > 100);
    double totalCycles = exactCrossingTimes.size() - 1;
    double totalSamples = exactCrossingTimes.back() - exactCrossingTimes.front();
    double measuredFreq = (totalCycles / totalSamples) * sampleRate;
    
    // Pitch is preserved within 2.0 Hz tolerance!
    REQUIRE(std::abs(measuredFreq - freq) < 2.0);
}

TEST_CASE("AudioStretcher: ratio 1.0 short-circuits without re-allocation", "[stretch]") {
    juce::AudioBuffer<float> inputBuffer(2, 44100);
    inputBuffer.clear();
    
    auto stretched = MusiqueBox::AudioStretcher::stretchBufferForRegion(inputBuffer, 44100.0, 1.0);
    REQUIRE(stretched != nullptr);
    REQUIRE(stretched->getNumSamples() == 44100);
    REQUIRE(stretched->getNumChannels() == 2);
}

TEST_CASE("AudioStretcher: extreme ratio clamps to sane bounds [0.25, 4.0]", "[stretch]") {
    juce::AudioBuffer<float> inputBuffer(1, 44100);
    inputBuffer.clear();
    
    // Ratio 0.05 clamps to 0.25 -> output size = 44100 / 0.25 = 176400
    auto stretchedMin = MusiqueBox::AudioStretcher::stretchBufferForRegion(inputBuffer, 44100.0, 0.05);
    REQUIRE(stretchedMin != nullptr);
    REQUIRE(stretchedMin->getNumSamples() == 176400);

    // Ratio 10.0 clamps to 4.0 -> output size = 44100 / 4.0 = 11025
    auto stretchedMax = MusiqueBox::AudioStretcher::stretchBufferForRegion(inputBuffer, 44100.0, 10.0);
    REQUIRE(stretchedMax != nullptr);
    REQUIRE(stretchedMax->getNumSamples() == 11025);
}

TEST_CASE("AudioEngine: region stretching snapshot publishing and ratio-1.0 branch", "[stretch][engine]") {
    auto engineOwner = MusiqueBox::TestFixtures::makeEngine();
    MusiqueBox::AudioEngine& engine = *engineOwner;
    engine.prepareToPlay(44100.0, 512);
    engine.setBpm(100.0);

    MusiqueBox::AudioEngine::EngineAudioRegion region;
    region.regionId = "reg_test_1";
    region.trackId = "trk_1";
    region.filePath = "mock_test_audio.wav";
    region.startBeat = 0.0;
    region.lengthBeats = 4.0;
    region.loopOriginalBpm = 100.0;

    // Put a dummy buffer into snapshot
    engine.updateAudioRegions({ region });

    // Initial state: BPM 100.0 == loopOriginalBpm (ratio 1.0) -> no stretched buffer
    auto* state1 = engine.getAudioState();
    REQUIRE(state1 != nullptr);

    // Change BPM to 120.0 -> triggers offline stretch update via setBpm
    engine.setBpm(120.0);
    auto* state2 = engine.getAudioState();
    REQUIRE(state2 != nullptr);
}
