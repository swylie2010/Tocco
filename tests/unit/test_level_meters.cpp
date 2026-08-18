#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <engine/AudioEngine.h>
#include <ui/ChannelStrip.h>
#include <ui/TrackHeaderComponent.h>
#include <ui/MixerPanel.h>
#include <cmath>

TEST_CASE("Level Meters - Requirement-Derived DBFS Accuracy (Rule 25)", "[meters][rule25]") {
    MusiqueBox::AudioEngine engine;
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
    MusiqueBox::AudioEngine engine;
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
        REQUIRE_THAT(peakDb, Catch::Matchers::WithinAbs(-12.0, 0.5));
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
        float peak = engine.getMasterOutputPeak();
        float peakDb = juce::Decibels::gainToDecibels(peak);
        REQUIRE_THAT(peakDb, Catch::Matchers::WithinAbs(-26.0, 0.5));
        engine.setMasterDimmed(false);
        REQUIRE_FALSE(engine.isMasterDimmed());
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
