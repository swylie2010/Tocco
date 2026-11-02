#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <engine/AudioEngine.h>
#include <ui/ChannelStrip.h>
#include <ui/TrackHeaderComponent.h>
#include <ui/MixerPanel.h>
#include <cmath>

#include "TestFixtures.h"

TEST_CASE("Level Meters - Requirement-Derived DBFS Accuracy (Rule 25)", "[meters][rule25]") {
    auto engineOwner = MusiqueBox::TestFixtures::makeEngine();
    MusiqueBox::AudioEngine& engine = *engineOwner;
    engine.prepareToPlay(44100.0, 512);

    // Requirement: A -6 dBFS sine wave into a track must read -6.0 dBFS on the meter within +/- 0.5 dB tolerance.
    // -6 dBFS amplitude = 10^(-6/20) = 0.5011872336f
    float minusSixDbAmp = 0.5011872336f;

    juce::AudioBuffer<float> inputBuffer(2, 512);
    juce::AudioBuffer<float> outputBuffer(2, 512);
    juce::MidiBuffer midiBuffer;

    inputBuffer.clear();
    // Fill channels with -6 dBFS sine wave
    float phaseDelta = 2.0f * juce::MathConstants<float>::pi * 1000.0f / 44100.0f;
    for (int s = 0; s < 512; ++s) {
        float sampleVal = std::sin(s * phaseDelta) * minusSixDbAmp;
        inputBuffer.setSample(0, s, sampleVal);
        inputBuffer.setSample(1, s, sampleVal);
    }

    MusiqueBox::AudioEngine::EngineTrackInfo track;
    track.id = "track_1";
    track.type = MusiqueBox::TrackType::Audio;
    track.isArmed = true;
    track.volumeDb = 0.0f;
    track.pan = 0.0f;
    track.meterIndex = engine.getOrCreateMeterIndex("track_1");

    std::vector<MusiqueBox::AudioEngine::EngineTrackInfo> tracks = { track };
    engine.updateTracks(tracks);

    // Run processBlock
    engine.processBlock(inputBuffer, outputBuffer, midiBuffer);

    float rawPeak = engine.getTrackInputPeak(track.meterIndex);

    // Convert raw peak to dBFS and assert musician-domain requirement (-6.0 dBFS +/- 0.5 dB)
    float peakDb = juce::Decibels::gainToDecibels(rawPeak);
    REQUIRE_THAT(peakDb, Catch::Matchers::WithinAbs(-6.0, 0.5));

    // Test ChannelStrip ballistics & clip latching
    MusiqueBox::ChannelStrip strip;
    int64_t nowMs = 1000;
    strip.updateMeter(rawPeak, nowMs);

    REQUIRE_THAT(strip.levelDbForTest(), Catch::Matchers::WithinAbs(-6.0, 0.5));
    REQUIRE_FALSE(strip.isClipLatchedForTest());

    // Test full-scale clipping (1.0f = 0 dBFS)
    strip.updateMeter(1.0f, nowMs + 50);
    REQUIRE(strip.isClipLatchedForTest() == true);

    // Clear clip
    strip.clearClip();
    REQUIRE_FALSE(strip.isClipLatchedForTest());

    // Test TrackHeaderComponent ballistics & peak hold
    MusiqueBox::TrackHeaderComponent header;
    header.updateMeter(rawPeak, nowMs);
    REQUIRE_THAT(header.levelDbForTest(), Catch::Matchers::WithinAbs(-6.0, 0.5));

    // Fast forward past peak hold time (1500ms) over multiple UI ticks and verify decay
    for (int i = 0; i < 20; ++i) {
        nowMs += 100;
        header.updateMeter(0.0001f, nowMs);
    }
    REQUIRE(header.levelDbForTest() < -20.0f);
}

TEST_CASE("Master Section - Attenuation, Mute, Dim, Output Routing, and Metering", "[master][mixer]") {
    auto engineOwner = MusiqueBox::TestFixtures::makeEngine();
    MusiqueBox::AudioEngine& engine = *engineOwner;
    engine.prepareToPlay(44100.0, 512);

    juce::AudioBuffer<float> inputBuffer(2, 512);
    juce::AudioBuffer<float> outputBuffer(2, 512);
    juce::MidiBuffer midiBuffer;

    float inputAmp = 0.5f; // approx -6 dBFS
    inputBuffer.clear();
    for (int s = 0; s < 512; ++s) {
        inputBuffer.setSample(0, s, inputAmp);
        inputBuffer.setSample(1, s, inputAmp);
    }

    MusiqueBox::AudioEngine::EngineTrackInfo track;
    track.id = "t1";
    track.type = MusiqueBox::TrackType::Audio;
    track.isArmed = true;
    track.volumeDb = 0.0f;
    track.pan = 0.0f;
    track.meterIndex = engine.getOrCreateMeterIndex("t1");
    engine.updateTracks({ track });

    SECTION("Master Volume DSP attenuation") {
        engine.setMasterVolumeDb(-6.0f);
        engine.processBlock(inputBuffer, outputBuffer, midiBuffer);
        float peak = engine.getMasterOutputPeak();
        float peakDb = juce::Decibels::gainToDecibels(peak);
        REQUIRE_THAT(peakDb, Catch::Matchers::WithinAbs(-12.02, 0.1));
    }

    SECTION("Fast-path vs Automated-path equivalence test") {
        engine.setMasterVolumeDb(-6.0f);

        // Fast path (unautomated volume)
        juce::AudioBuffer<float> outFast(2, 512);
        engine.processBlock(inputBuffer, outFast, midiBuffer);
        float peakFast = engine.getMasterOutputPeak();
        float peakDbFast = juce::Decibels::gainToDecibels(peakFast);

        // Automation path (with flat 0 dB volume automation lane)
        MusiqueBox::AudioEngine::EngineTrackInfo autoTrack = track;
        MusiqueBox::AutomationLane volLane;
        volLane.parameterId = "volume";
        volLane.points.push_back({ "ap_1", 0.0, 0.0f });
        volLane.points.push_back({ "ap_2", 16.0, 0.0f });
        autoTrack.automationLanes.push_back(volLane);
        engine.updateTracks({ autoTrack });

        juce::AudioBuffer<float> outAuto(2, 512);
        engine.processBlock(inputBuffer, outAuto, midiBuffer);
        float peakAuto = engine.getMasterOutputPeak();
        float peakDbAuto = juce::Decibels::gainToDecibels(peakAuto);

        REQUIRE_THAT(peakDbFast, Catch::Matchers::WithinAbs(-12.02, 0.1));
        REQUIRE_THAT(peakDbAuto, Catch::Matchers::WithinAbs(-12.02, 0.1));
        REQUIRE_THAT(peakDbFast, Catch::Matchers::WithinAbs(peakDbAuto, 0.01));

        // Sample-by-sample equivalence
        for (int s = 0; s < 512; ++s) {
            REQUIRE_THAT(outFast.getSample(0, s), Catch::Matchers::WithinAbs(outAuto.getSample(0, s), 0.001f));
        }
    }

    SECTION("Master Mute silences output") {
        engine.setMasterMuted(true);
        REQUIRE(engine.isMasterMuted());
        engine.processBlock(inputBuffer, outputBuffer, midiBuffer);
        float peak = engine.getMasterOutputPeak();
        REQUIRE(peak == 0.0f);
        engine.setMasterMuted(false);
        REQUIRE_FALSE(engine.isMasterMuted());
    }

    SECTION("Master Dim attenuates output by 20 dB") {
        engine.setMasterVolumeDb(0.0f);
        engine.setMasterDimmed(true);
        REQUIRE(engine.isMasterDimmed());
        engine.processBlock(inputBuffer, outputBuffer, midiBuffer);
        // F68: Dim turns down the SPEAKERS, so it is read from the output. The master
        // meter reads the mix an export would contain, so it does not move with Dim.
        float peakDb = juce::Decibels::gainToDecibels(outputBuffer.getMagnitude(0, 0, outputBuffer.getNumSamples()));
        REQUIRE_THAT(peakDb, Catch::Matchers::WithinAbs(-26.02, 0.1));
        REQUIRE_THAT(juce::Decibels::gainToDecibels(engine.getMasterOutputPeak()), Catch::Matchers::WithinAbs(-6.02, 0.1));
        engine.setMasterDimmed(false);
        REQUIRE_FALSE(engine.isMasterDimmed());
    }

    SECTION("Muted track aux send contributes silence to bus render") {
        auto sendEngineOwner = MusiqueBox::TestFixtures::makeEngine();
        MusiqueBox::AudioEngine& sendEngine = *sendEngineOwner;
        sendEngine.prepareToPlay(44100.0, 512);

        MusiqueBox::AudioEngine::EngineTrackInfo srcTrack;
        srcTrack.id = "trk_src";
        srcTrack.type = MusiqueBox::TrackType::Audio;
        srcTrack.isArmed = true;
        srcTrack.volumeDb = 0.0f;
        srcTrack.meterIndex = sendEngine.getOrCreateMeterIndex("trk_src");

        MusiqueBox::AudioEngine::EngineTrackInfo busTrack;
        busTrack.id = "trk_bus";
        busTrack.type = MusiqueBox::TrackType::Bus;
        busTrack.volumeDb = 0.0f;
        busTrack.meterIndex = sendEngine.getOrCreateMeterIndex("trk_bus");

        MusiqueBox::AudioEngine::EngineAuxSend auxSend;
        auxSend.targetTrackId = "trk_bus";
        auxSend.sendLevelDb = 0.0f;
        auxSend.isPreFader = false;
        srcTrack.sends.push_back(auxSend);

        // When srcTrack is muted, send should contribute NOTHING to bus
        srcTrack.isMuted = true;
        sendEngine.updateTracks({ srcTrack, busTrack });

        juce::AudioBuffer<float> inBuf(2, 512);
        juce::AudioBuffer<float> outBuf(2, 512);
        juce::MidiBuffer midiBuf;
        inBuf.clear();
        for (int s = 0; s < 512; ++s) inBuf.setSample(0, s, 0.5f);

        sendEngine.processBlock(inBuf, outBuf, midiBuf);
        REQUIRE(outBuf.getMagnitude(0, 512) == 0.0f);

        // When unmuted, send contributes to bus render
        srcTrack.isMuted = false;
        sendEngine.updateTracks({ srcTrack, busTrack });
        sendEngine.processBlock(inBuf, outBuf, midiBuf);
        REQUIRE(outBuf.getMagnitude(0, 512) > 0.0f);
    }

    SECTION("Master Output Pair selection") {
        engine.setOutputPair(1);
        REQUIRE(engine.getOutputPair() == 1);
        engine.setOutputPair(0);
        REQUIRE(engine.getOutputPair() == 0);
    }

    SECTION("MixerPanel Master Meter ballistics & clipping") {
        MusiqueBox::MixerPanel::Widgets w;
        MusiqueBox::MixerPanel mixerPanel(w);
        int64_t nowMs = 2000;
        mixerPanel.updateMasterMeter(0.5f, 0.5f, nowMs); // -6 dBFS
        REQUIRE_THAT(mixerPanel.masterLevelDbForTest(), Catch::Matchers::WithinAbs(-6.0, 0.5));
        REQUIRE_FALSE(mixerPanel.isMasterClipLatchedForTest());

        // Full scale 1.0f (0 dBFS) triggers clip indicator
        mixerPanel.updateMasterMeter(1.0f, 1.0f, nowMs + 100);
        REQUIRE(mixerPanel.isMasterClipLatchedForTest());

        mixerPanel.clearMasterClip();
        REQUIRE_FALSE(mixerPanel.isMasterClipLatchedForTest());
    }
}
