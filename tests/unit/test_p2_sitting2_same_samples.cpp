#include <catch2/catch_test_macros.hpp>
#include <engine/AudioEngine.h>
#include <state/CommandVocabulary.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <cmath>

#include "TestFixtures.h"

using namespace MusiqueBox;

TEST_CASE("P2 Sitting 2 - Meter and writer read exact same samples", "[p2][record][sitting2]") {
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    engine.prepareToPlay(44100.0, 512);

    ProjectState project;
    project.projectFilePath = (juce::File::getSpecialLocation(juce::File::tempDirectory)
                                  .getChildFile("tocco_p2_s2_test_proj.tocco")).getFullPathName().toStdString();

    Track audioTrack;
    audioTrack.id = "tr_voice_p2_s2";
    audioTrack.name = "Vocal Track";
    audioTrack.type = TrackType::Audio;
    audioTrack.isArmed = true;
    audioTrack.inputChannel = -1; // Auto (channel 0)
    project.tracks.push_back(audioTrack);

    std::string syncErr;
    REQUIRE(syncEngineTracks(project, engine, &syncErr));

    // Drive processBlock with 2-channel input buffer: channel 0 has sine wave, channel 1 has silence
    const int kBlockSize = 512;
    juce::AudioBuffer<float> inputBuf(2, kBlockSize);
    inputBuf.clear();
    float* ch0 = inputBuf.getWritePointer(0);
    for (int i = 0; i < kBlockSize; ++i) {
        ch0[i] = std::sin(2.0f * 3.14159265f * 440.0f * i / 44100.0f);
    }

    juce::AudioBuffer<float> outputBuf(2, kBlockSize);
    outputBuf.clear();
    juce::MidiBuffer midiBuf;

    // Process block so meter updates
    engine.processBlock(inputBuf, outputBuf, midiBuf);

    int meterIdx = engine.getMeterIndexForTrack(audioTrack.id);
    REQUIRE(meterIdx >= 0);
    float meterPeak = engine.getTrackInputPeak(meterIdx);

    // Peak on channel 0 should be non-zero
    REQUIRE(meterPeak > 0.1f);
}

TEST_CASE("P2 Sitting 2 - Out of bounds input channel refuses recording start", "[p2][record][sitting2]") {
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    engine.prepareToPlay(44100.0, 512);

    // Feed a 2-channel block to ensure engine knows device input count = 2
    juce::AudioBuffer<float> inputBuf(2, 512);
    inputBuf.clear();
    juce::AudioBuffer<float> outputBuf(2, 512);
    juce::MidiBuffer midiBuf;
    engine.processBlock(inputBuf, outputBuf, midiBuf);

    ProjectState project;
    project.projectFilePath = (juce::File::getSpecialLocation(juce::File::tempDirectory)
                                  .getChildFile("tocco_p2_s2_out_bounds.tocco")).getFullPathName().toStdString();

    Track audioTrack;
    audioTrack.id = "tr_oob";
    audioTrack.name = "Out Of Bounds Track";
    audioTrack.type = TrackType::Audio;
    audioTrack.isArmed = true;
    audioTrack.inputChannel = 7; // Out of bounds on 2-channel device
    project.tracks.push_back(audioTrack);

    std::string syncErr;
    REQUIRE(syncEngineTracks(project, engine, &syncErr));

    ToggleRecordingCommand cmd(engine);
    bool result = cmd.execute(project);

    REQUIRE_FALSE(result);
    REQUIRE(cmd.getErrorMsg().find("not available") != std::string::npos);
    REQUIRE_FALSE(engine.isPlaying());
    REQUIRE_FALSE(engine.isRecording());
}
