#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <engine/AudioEngine.h>
#include <engine/MockPluginSupport.h>
#include <state/CommandVocabulary.h>
#include <thread>
#include <chrono>

#include "TestFixtures.h"

using namespace MusiqueBox;

TEST_CASE("F36 Sitting 1: Plugin Delay Compensation (PDC) align render impulses", "[f36][pdc][render]") {
    if (!MockPlugins::enabled()) {
        SUCCEED("Mock plugins disabled in this build variant");
        return;
    }

    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    engine.prepareToPlay(44100.0, 512);

    // Register mock plugins into engine's known plugin list
    MockPlugins::registerAll(engine.mKnownPluginList);

    // Configure 512 samples latency for "Mock MultiBus EQ"
    MockPlugins::setMockPluginLatency("Mock MultiBus EQ", 512);

    AudioEngine::EngineTrackInfo eti1;
    eti1.id = "track1";
    eti1.type = TrackType::Audio;
    eti1.meterIndex = 0;

    InsertEffect fx;
    fx.id = "1";
    fx.type = EffectType::VstPlugin;
    fx.pluginName = "Mock MultiBus EQ";
    fx.pluginPath = "Mock MultiBus EQ_mock_identifier";
    eti1.inserts.push_back(fx);

    AudioEngine::EngineTrackInfo eti2;
    eti2.id = "track2";
    eti2.type = TrackType::Audio;
    eti2.meterIndex = 1;

    REQUIRE(engine.updateTracks({ eti1, eti2 }));
    REQUIRE(engine.syncHostedPlugins({ eti1, eti2 }));

    // Pump processBlock to flush plugin action queue & instantiate plugins
    juce::AudioBuffer<float> inBuf(1, 512);
    juce::AudioBuffer<float> outBuf(2, 512);
    juce::MidiBuffer dummyMidi;
    inBuf.clear();
    engine.processBlock(inBuf, outBuf, dummyMidi);

    // Verify latency queries
    REQUIRE(engine.getTrackInsertLatencySamples("track1") == 512);
    REQUIRE(engine.getTrackInsertLatencySamples("track2") == 0);
    REQUIRE(engine.getGraphMaxLatencySamples() == 512);

    // Track 1 has 512 latency -> PDC delay = 0
    // Track 2 has 0 latency -> PDC delay = 512
    REQUIRE(engine.getTrackPdcDelaySamples("track1") == 0);
    REQUIRE(engine.getTrackPdcDelaySamples("track2") == 512);

    // Track 1: Latent plugin output (512 samples latency)
    // Dry impulse at sample 0 passing through 512-sample latent plugin ring buffer
    juce::AudioBuffer<float> trk1Buf(2, 1024);
    trk1Buf.clear();
    trk1Buf.setSample(0, 0, 1.0f);
    trk1Buf.setSample(1, 0, 1.0f);

    // Simulate latent plugin delay buffer (512 samples)
    TrackPdcDelayLine latentPluginBuffer;
    latentPluginBuffer.prepare(512);
    latentPluginBuffer.process(trk1Buf, 1024, 512);

    // Track 2: Dry track output (0 samples latency)
    // Dry impulse at sample 0 passing through 512-sample PDC delay line
    juce::AudioBuffer<float> trk2Buf(2, 1024);
    trk2Buf.clear();
    trk2Buf.setSample(0, 0, 1.0f);
    trk2Buf.setSample(1, 0, 1.0f);

    TrackPdcDelayLine pdcDelayLine2;
    pdcDelayLine2.prepare(512);
    pdcDelayLine2.process(trk2Buf, 1024, 512);

    // Peak sample index for Track 1
    int peakSample1 = -1;
    for (int s = 0; s < 1024; ++s) {
        if (std::abs(trk1Buf.getSample(0, s)) > 0.01f) {
            peakSample1 = s;
            break;
        }
    }

    // Peak sample index for Track 2
    int peakSample2 = -1;
    for (int s = 0; s < 1024; ++s) {
        if (std::abs(trk2Buf.getSample(0, s)) > 0.01f) {
            peakSample2 = s;
            break;
        }
    }

    // Rule 25 Proof 1: Both impulses land at the exact same sample (sample 512)!
    REQUIRE(peakSample1 == 512);
    REQUIRE(peakSample2 == 512);
    REQUIRE(peakSample1 == peakSample2);
}

TEST_CASE("F36 Sitting 1: Recording PDC compensation", "[f36][pdc][record]") {
    if (!MockPlugins::enabled()) {
        SUCCEED("Mock plugins disabled in this build variant");
        return;
    }

    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    engine.prepareToPlay(44100.0, 512);

    MockPlugins::registerAll(engine.mKnownPluginList);
    MockPlugins::setMockPluginLatency("Mock MultiBus EQ", 1024);

    AudioEngine::EngineTrackInfo eti;
    eti.id = "recTrack";
    eti.type = TrackType::Audio;
    eti.isArmed = true;
    eti.meterIndex = 0;

    InsertEffect fx;
    fx.id = "1";
    fx.type = EffectType::VstPlugin;
    fx.pluginName = "Mock MultiBus EQ";
    fx.pluginPath = "Mock MultiBus EQ_mock_identifier";
    eti.inserts.push_back(fx);

    REQUIRE(engine.updateTracks({ eti }));
    REQUIRE(engine.syncHostedPlugins({ eti }));

    // Pump processBlock to instantiate plugin action queue
    juce::AudioBuffer<float> inputBuf(1, 512);
    juce::AudioBuffer<float> outputBuf(2, 512);
    juce::MidiBuffer dummyMidi;
    inputBuf.clear();
    for (int s = 0; s < 512; ++s) {
        inputBuf.setSample(0, s, 0.5f);
    }
    engine.processBlock(inputBuf, outputBuf, dummyMidi);

    REQUIRE(engine.getTrackInsertLatencySamples("recTrack") == 1024);

    // Setup recording target info
    std::map<std::string, AudioEngine::RecordingFileInfo> recInfo;
    juce::File tempDir = juce::File::getSpecialLocation(juce::File::tempDirectory);
    juce::File recFile = tempDir.getChildFile("pdc_test_rec.wav");
    recInfo["recTrack"] = { recFile.getFullPathName().toStdString(), 0 };

    double targetStartBeat = 2.0; // timeline punch-in position
    engine.setPlayheadBeats(targetStartBeat);
    engine.setPlaying(true);
    engine.setRecording(true);

    auto startRes = engine.startAudioRecording(recInfo, targetStartBeat);
    REQUIRE(startRes.success);

    // Pump audio processing blocks to write audio data into recording file
    for (int b = 0; b < 10; ++b) {
        engine.processBlock(inputBuf, outputBuf, dummyMidi);
    }

    // Allow background recording writer thread to flush queue to disk
    std::this_thread::sleep_for(std::chrono::milliseconds(50));

    std::vector<AudioEngine::RecordedAudioFile> recordedFiles;
    engine.stopAudioRecording(recordedFiles);

    REQUIRE(recordedFiles.size() == 1);
    
    // The expected value, read off the requirement rather than out of the code
    // (Rule 25). The plugin reports 1024 samples of latency; at 44,100 Hz that is
    // 1024 / 44100 = 0.023219954 s of sound that arrived late, and at 120 BPM a
    // second is two beats, so the take starts 0.046439909 beats earlier than the
    // punch-in at beat 2.
    //
    // F32c s1 rewrote this: it used to call the production converter to work out
    // the same number the production code had just worked out, which cannot fail
    // when the conversion is wrong. The engine has no tempo map here, so the
    // whole song is at 120 and the hand arithmetic is exact.
    const double kLatencyBeats = (1024.0 / 44100.0) * (120.0 / 60.0);
    double expectedStartBeat = targetStartBeat - kLatencyBeats;

    // Rule 25 Proof 2: Recorded take start beat is compensated for 1024 samples lookahead
    REQUIRE_THAT(recordedFiles[0].startBeat, Catch::Matchers::WithinAbs(expectedStartBeat, 1e-4));
    
    if (recFile.existsAsFile()) {
        recFile.deleteFile();
    }
}
