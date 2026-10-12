#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>
#include <state/StateModels.h>
#include <state/CommandVocabulary.h>
#include <engine/AudioEngine.h>
#include <shadow/ShadowState.h>

#include "TestFixtures.h"

using namespace MusiqueBox;
using Catch::Approx;

TEST_CASE("F33 Sitting 1 - Master Bus Limiter Ceiling Verification", "[f33][master][limiter]") {
    ProjectState project;
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    UndoStack stack;

    // Create a track that produces a sine wave peaking near 0 dBFS (amplitude 1.0 = 0 dBFS)
    Track track;
    track.id = "trk_1";
    track.name = "Audio Tone";
    track.type = TrackType::Audio;
    track.volumeDb = 0.0f;

    project.tracks.push_back(track);

    syncEngineTracks(project, engine);
    engine.prepareToPlay(44100.0, 512);

    // Place a limiter on the master bus with -6.0 dBFS ceiling
    InsertEffect limiterFx;
    limiterFx.id = "master_limiter";
    limiterFx.type = EffectType::Limiter;
    limiterFx.limiterCeiling = -6.0f;
    limiterFx.limiterRelease = 50.0f;

    bool addOk = stack.executeCommand(std::make_unique<AddMasterInsertCommand>(engine, limiterFx), project);
    REQUIRE(addOk);
    REQUIRE(project.masterInserts.size() == 1);
    REQUIRE(project.masterInserts[0].limiterCeiling == Approx(-6.0f));

    // Process an audio block through the engine where the input sum is a 0 dBFS sine wave
    juce::AudioBuffer<float> inputBuffer(2, 512);
    juce::AudioBuffer<float> outputBuffer(2, 512);
    juce::MidiBuffer midiMessages;

    // Fill outputBuffer with 0 dBFS signal (amplitude 1.0) simulating summed track output before master processing
    for (int s = 0; s < 512; ++s) {
        float sampleVal = std::sin(2.0f * juce::MathConstants<float>::pi * 440.0f * s / 44100.0f);
        outputBuffer.setSample(0, s, sampleVal);
        outputBuffer.setSample(1, s, sampleVal);
    }

    // Pass through AudioEngine master insert processing
    engine.setPlaying(true);
    engine.processBlock(inputBuffer, outputBuffer, midiMessages);

    // Assert that the output peak level is at or below -6.0 dBFS (gain <= 10^(-6/20) ~ 0.501187)
    float maxPeak = 0.0f;
    for (int c = 0; c < outputBuffer.getNumChannels(); ++c) {
        float peak = outputBuffer.getMagnitude(c, 0, 512);
        if (peak > maxPeak) maxPeak = peak;
    }

    float expectedMaxGain = juce::Decibels::decibelsToGain(-6.0f); // ~0.501187
    REQUIRE(maxPeak <= Approx(expectedMaxGain).margin(0.05f));
}

TEST_CASE("F33 Sitting 1 - Master Gentle Glue Preset Application", "[f33][master][preset]") {
    ProjectState project;
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    UndoStack stack;

    // Apply master_gentle_glue preset to master strip
    bool presetOk = stack.executeCommand(std::make_unique<ApplyMasterPresetCommand>(engine, "master_gentle_glue"), project);
    REQUIRE(presetOk);

    REQUIRE(project.masterInserts.size() == 2);
    REQUIRE(project.masterInserts[0].type == EffectType::Compressor);
    REQUIRE(project.masterInserts[0].compThresholdDb == Approx(-8.0f));
    REQUIRE(project.masterInserts[0].compRatio == Approx(1.5f));

    REQUIRE(project.masterInserts[1].type == EffectType::Limiter);
    REQUIRE(project.masterInserts[1].limiterCeiling == Approx(-0.3f));

    REQUIRE(project.activeMasterPreset == "Master — gentle glue");

    // Test Undo of ApplyMasterPresetCommand
    bool undoOk = stack.undo(project);
    REQUIRE(undoOk);
    REQUIRE(project.masterInserts.empty());

    // Test Redo
    bool redoOk = stack.redo(project);
    REQUIRE(redoOk);
    REQUIRE(project.masterInserts.size() == 2);
}

TEST_CASE("F33 Sitting 1 - Master Inserts ShadowState JSON Serialization Round-trip", "[f33][master][serialization]") {
    ProjectState project;

    InsertEffect eqFx;
    eqFx.id = "m_eq";
    eqFx.type = EffectType::EQ;
    eqFx.eqHighGain = 2.0f;
    eqFx.eqLowGain = -1.5f;

    InsertEffect limiterFx;
    limiterFx.id = "m_limiter";
    limiterFx.type = EffectType::Limiter;
    limiterFx.limiterCeiling = -0.5f;

    project.masterInserts.push_back(eqFx);
    project.masterInserts.push_back(limiterFx);
    project.activeMasterPreset = "Custom Master";

    std::string jsonStr = serializeProject(project, 0.0, false);
    REQUIRE_FALSE(jsonStr.empty());

    ProjectState restoredProject;
    bool deserializeOk = deserializeProject(jsonStr, restoredProject);
    REQUIRE(deserializeOk);

    REQUIRE(restoredProject.masterInserts.size() == 2);
    REQUIRE(restoredProject.masterInserts[0].id == "m_eq");
    REQUIRE(restoredProject.masterInserts[0].type == EffectType::EQ);
    REQUIRE(restoredProject.masterInserts[1].id == "m_limiter");
    REQUIRE(restoredProject.masterInserts[1].type == EffectType::Limiter);
    REQUIRE(restoredProject.masterInserts[1].limiterCeiling == Approx(-0.5f));
    REQUIRE(restoredProject.activeMasterPreset == "Custom Master");
}
