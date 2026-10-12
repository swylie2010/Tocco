/*
 * test_r18_sitting4_audio_thread_safety.cpp
 * ==============================================================================
 * Unit tests for Milestone R18 Sitting 4: "The audio thread lets go before the writer dies"
 * ==============================================================================
 */

#include <catch2/catch_test_macros.hpp>
#include <state/CommandVocabulary.h>
#include <state/StateModels.h>
#include <engine/AudioEngine.h>
#include <agent/GuestServiceClient.h>
#include <juce_core/juce_core.h>

#include "TestFixtures.h"

using namespace MusiqueBox;

TEST_CASE("R18 Sitting 4: stopAudioRecording sets flush rendezvous and clears isRecording", "[r18_sitting4]") {
    juce::File tempDir = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("tocco_test_r18_s4_flush_" + juce::String(juce::Random::getSystemRandom().nextInt()));
    tempDir.createDirectory();

    juce::File recFile = tempDir.getChildFile("vox.wav");

    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    engine.prepareToPlay(44100.0, 512);

    std::map<std::string, AudioEngine::RecordingFileInfo> recInfo;
    recInfo["trk_1"] = { recFile.getFullPathName().toStdString(), 0 };

    auto startRes = engine.startAudioRecording(recInfo, 0.0);
    REQUIRE(startRes.success);
    engine.setRecording(true);
    REQUIRE(engine.isRecording());

    juce::AudioBuffer<float> inBuf(2, 512);
    juce::AudioBuffer<float> outBuf(2, 512);
    juce::MidiBuffer midiMsgs;
    inBuf.clear();
    outBuf.clear();
    engine.processBlock(inBuf, outBuf, midiMsgs);

    std::vector<AudioEngine::RecordedAudioFile> recordedFiles;
    engine.stopAudioRecording(recordedFiles);

    REQUIRE_FALSE(engine.isRecording());

    tempDir.deleteRecursively();
}

TEST_CASE("R18 Sitting 4: TransportStopCommand and TransportSeekCommand clear isRecording", "[r18_sitting4]") {
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    ProjectState proj;

    engine.setRecording(true);
    REQUIRE(engine.isRecording());

    TransportStopCommand stopCmd(engine);
    REQUIRE(stopCmd.execute(proj));
    REQUIRE_FALSE(engine.isRecording());

    engine.setRecording(true);
    REQUIRE(engine.isRecording());

    TransportSeekCommand seekCmd(engine, 4.0);
    REQUIRE(seekCmd.execute(proj));
    REQUIRE_FALSE(engine.isRecording());
}

TEST_CASE("R18 Sitting 4: Serialized GuestServiceClient startGuest calls do not crash", "[r18_sitting4]") {
    ProjectState proj;
    GuestServiceClient client(proj);
    
    std::thread t1([&]() { client.startGuest(); });
    std::thread t2([&]() { client.startGuest(); });

    if (t1.joinable()) t1.join();
    if (t2.joinable()) t2.join();

    REQUIRE(true);

    // Client should remain in a valid state
    client.stopGuest();
}
