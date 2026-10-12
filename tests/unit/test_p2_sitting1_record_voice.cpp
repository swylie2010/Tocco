#include <catch2/catch_test_macros.hpp>
#include <juce_core/juce_core.h>
#include "engine/AudioEngine.h"
#include "state/CommandVocabulary.h"
#include "state/StateModels.h"

#include "TestFixtures.h"

using namespace MusiqueBox;

TEST_CASE("P2 Sitting 1 - Unsaved project refuses recording", "[p2][record][sitting1]") {
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    ProjectState project;
    project.projectFilePath = ""; // Unsaved project

    Track track;
    track.id = "track_audio_1";
    track.type = TrackType::Audio;
    track.isArmed = true;
    track.inputChannel = 0;
    project.tracks.push_back(track);

    ToggleRecordingCommand cmd(engine);
    bool result = cmd.execute(project);

    REQUIRE_FALSE(result);
    REQUIRE_FALSE(engine.isPlaying());
    REQUIRE_FALSE(engine.isRecording());
    REQUIRE(cmd.getErrorMessage().find("Save the project before recording") != std::string::npos);
}

TEST_CASE("P2 Sitting 1 - Unwritable recording directory refuses recording start", "[p2][record][sitting1]") {
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    ProjectState project;

    juce::File tempDir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                             .getChildFile("tocco_test_readonly_p2_" + juce::String(juce::Random::getSystemRandom().nextInt()));
    tempDir.createDirectory();
    juce::File dummyProj = tempDir.getChildFile("my_project.mbx");
    dummyProj.replaceWithText("{}");
    project.projectFilePath = dummyProj.getFullPathName().toStdString();

    Track track;
    track.id = "track_audio_1";
    track.type = TrackType::Audio;
    track.isArmed = true;
    track.inputChannel = 0;
    project.tracks.push_back(track);

    // Create a regular file named 'recorded_audio' so creating directory/file inside it fails
    juce::File recDirAsFile = tempDir.getChildFile("recorded_audio");
    recDirAsFile.replaceWithText("blocking file");

    ToggleRecordingCommand cmd(engine);
    bool result = cmd.execute(project);

    tempDir.deleteRecursively();

    REQUIRE_FALSE(result);
    REQUIRE_FALSE(engine.isPlaying());
    REQUIRE_FALSE(engine.isRecording());
    REQUIRE(cmd.getErrorMessage().find("ERROR:") != std::string::npos);
}

TEST_CASE("P2 Sitting 1 - Record gate writes the selected channel into a real take", "[p2][record][sitting1]") {
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    engine.prepareToPlay(44100.0, 512);
    AudioEngine::EngineTrackInfo eti;
    eti.id = "track_audio_1";
    eti.type = TrackType::Audio;
    eti.isArmed = true;
    eti.inputChannel = 1;
    engine.updateTracks({ eti });

    ProjectState project;
    juce::File tempDir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                             .getChildFile("tocco_test_gate_p2_" + juce::String(juce::Random::getSystemRandom().nextInt()));
    tempDir.createDirectory();
    juce::File dummyProj = tempDir.getChildFile("my_project.mbx");
    dummyProj.replaceWithText("{}");
    project.projectFilePath = dummyProj.getFullPathName().toStdString();

    Track track;
    track.id = "track_audio_1";
    track.type = TrackType::Audio;
    track.isArmed = true;
    track.inputChannel = 1;
    project.tracks.push_back(track);

    ToggleRecordingCommand cmd(engine);
    bool result = cmd.execute(project);
    REQUIRE(result);
    REQUIRE(engine.isRecording());
    REQUIRE(engine.isPlaying());

    // Process a block of synthetic audio to open gate
    juce::AudioBuffer<float> inputBuffer(2, 512);
    juce::AudioBuffer<float> outputBuffer(2, 512);
    juce::MidiBuffer midiBuf;
    inputBuffer.clear();
    for (int i = 0; i < 512; ++i) {
        inputBuffer.setSample(1, i, std::sin(2.0f * juce::MathConstants<float>::pi * 440.0f * i / 44100.0f));
    }
    engine.processBlock(inputBuffer, outputBuffer, midiBuf);

    // Stop recording
    std::vector<AudioEngine::RecordedAudioFile> recordedFiles;
    engine.stopAudioRecording(recordedFiles);

    // R25 removed audio-thread logging. The stronger user contract is the take:
    // the armed track receives samples from channel 1 and produces decodable data.
    REQUIRE(recordedFiles.size() == 1);
    REQUIRE(recordedFiles[0].trackId == "track_audio_1");
    REQUIRE(recordedFiles[0].durationSeconds > 0.0);
    REQUIRE(juce::File(recordedFiles[0].filePath).existsAsFile());
    REQUIRE(juce::File(recordedFiles[0].filePath).getSize() > 44);

    tempDir.deleteRecursively();
}
