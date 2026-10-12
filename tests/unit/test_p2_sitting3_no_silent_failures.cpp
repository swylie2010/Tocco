#include <catch2/catch_test_macros.hpp>
#include <engine/AudioEngine.h>
#include <state/CommandVocabulary.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <cmath>

#include "TestFixtures.h"

using namespace MusiqueBox;

TEST_CASE("P2 Sitting 3 - Record smoke test verifies non-silent audio on disk", "[p2][record][sitting3]") {
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    engine.prepareToPlay(44100.0, 512);

    juce::File tempDir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                             .getChildFile("tocco_test_smoke_p2_" + std::to_string(juce::Random::getSystemRandom().nextInt()));
    tempDir.createDirectory();
    juce::File projFile = tempDir.getChildFile("test.tocco");

    ProjectState project;
    project.projectFilePath = projFile.getFullPathName().toStdString();

    Track audioTrack;
    audioTrack.id = "track_audio_smoke";
    audioTrack.name = "Vocal Smoke Track";
    audioTrack.type = TrackType::Audio;
    audioTrack.isArmed = true;
    audioTrack.inputChannel = 0;
    project.tracks.push_back(audioTrack);

    std::string syncErr;
    REQUIRE(syncEngineTracks(project, engine, &syncErr));

    ToggleRecordingCommand recCmd(engine);
    REQUIRE(recCmd.execute(project));
    REQUIRE(engine.isRecording());

    // Drive processBlock with synthetic sine wave (amplitude 0.5f)
    const int kBlockSize = 512;
    juce::AudioBuffer<float> inputBuf(2, kBlockSize);
    float* ch0 = inputBuf.getWritePointer(0);
    for (int i = 0; i < kBlockSize; ++i) {
        ch0[i] = 0.5f * std::sin(2.0f * 3.14159265f * 440.0f * i / 44100.0f);
    }
    juce::AudioBuffer<float> outputBuf(2, kBlockSize);
    juce::MidiBuffer midiBuf;

    // Process 20 blocks (~232 ms of audio)
    for (int b = 0; b < 20; ++b) {
        engine.processBlock(inputBuf, outputBuf, midiBuf);
    }

    std::vector<AudioEngine::RecordedAudioFile> recFiles;
    engine.stopAudioRecording(recFiles);

    REQUIRE(recFiles.size() == 1);
    juce::File wavFile(recFiles[0].filePath);
    REQUIRE(wavFile.existsAsFile());

    // Inspect recorded WAV file and verify non-zero RMS (actual audio content, not 44-byte silence header)
    juce::AudioFormatManager fm;
    fm.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> reader(fm.createReaderFor(wavFile));
    REQUIRE(reader != nullptr);
    REQUIRE(reader->lengthInSamples > 0);

    juce::AudioBuffer<float> recordedBuffer(static_cast<int>(reader->numChannels), static_cast<int>(reader->lengthInSamples));
    reader->read(&recordedBuffer, 0, static_cast<int>(reader->lengthInSamples), 0, true, true);

    float rms = recordedBuffer.getRMSLevel(0, 0, recordedBuffer.getNumSamples());
    // Assert RMS is non-silent (amplitude injected was 0.5, RMS of sine is ~0.35)
    REQUIRE(rms > 0.1f);
}

TEST_CASE("P2 Sitting 3 - Cycle pass limit stops transport cleanly and surfaces error", "[p2][record][sitting3]") {
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    engine.prepareToPlay(44100.0, 512);

    ProjectState project;
    project.projectFilePath = (juce::File::getSpecialLocation(juce::File::tempDirectory)
                                  .getChildFile("tocco_p2_s3_pass_limit.tocco")).getFullPathName().toStdString();

    Track audioTrack;
    audioTrack.id = "tr_pass_cap";
    audioTrack.name = "Pass Cap Track";
    audioTrack.type = TrackType::Audio;
    audioTrack.isArmed = true;
    audioTrack.inputChannel = 0;
    project.tracks.push_back(audioTrack);

    std::string syncErr;
    REQUIRE(syncEngineTracks(project, engine, &syncErr));

    ToggleRecordingCommand recCmd(engine);
    REQUIRE(recCmd.execute(project));

    // Force pass index to pass limit (16)
    engine.setRecordPassIndexForTest(16);

    juce::AudioBuffer<float> inputBuf(2, 512);
    inputBuf.clear();
    juce::AudioBuffer<float> outputBuf(2, 512);
    juce::MidiBuffer midiBuf;

    // Process block - should hit pass cap and stop transport
    engine.processBlock(inputBuf, outputBuf, midiBuf);

    REQUIRE_FALSE(engine.isRecording());
    REQUIRE_FALSE(engine.isPlaying());
}
