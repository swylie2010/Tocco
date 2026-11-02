#include <catch2/catch_test_macros.hpp>
#include <state/StateModels.h>
#include <state/CommandVocabulary.h>
#include <state/UndoStack.h>
#include <engine/AudioEngine.h>
#include <ui/MainComponent.h>

#include "TestFixtures.h"

using namespace MusiqueBox;

TEST_CASE("R12 Sitting 3 - Crash-Grade Five Fixes", "[r12][s3]") {
    ProjectState project;
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    UndoStack undoStack;

    auto mainCompOwner = TestFixtures::makeMainComponent(project, engine, undoStack);
    MainComponent& mainComp = *mainCompOwner;

    SECTION("A22-6: AudioDeviceManager is non-null upon MainComponent creation") {
        REQUIRE_NOTHROW(mainComp.getDeviceManager());
    }

    SECTION("A22-4: Hosted instrument receives sequenced MIDI from mTrackMidiBuffer") {
        Track track;
        track.id = "trk_inst";
        track.name = "Instrument Track";
        track.type = TrackType::Midi;

        MidiNote note;
        note.id = "note_1";
        note.pitch = 60; // C4
        note.velocity = 0.8f;
        note.startBeat = 0.0;
        note.lengthBeats = 1.0;

        Region region;
        region.id = "reg_1";
        region.type = RegionType::Midi;
        region.startBeat = 0.0;
        region.lengthBeats = 4.0;
        region.midiNotes.push_back(note);

        track.regions.push_back(region);
        project.tracks.push_back(track);

        // Load Mock Synth instrument
        SetTrackInstrumentCommand cmd(&engine, "trk_inst", "Mock Synth", "Mock Synth_mock_identifier");
        REQUIRE(cmd.execute(project));

        engine.syncProjectGlobalState(project);
        syncEngineTracks(project, engine);
        syncEngineMidiNotes(project, engine);
        engine.prepareToPlay(44100.0, 512);
        engine.setPlaying(true);

        juce::AudioBuffer<float> inputBuffer(2, 512);
        inputBuffer.clear();
        juce::AudioBuffer<float> outputBuffer(2, 512);
        outputBuffer.clear();
        juce::MidiBuffer incomingMidi;

        engine.processBlock(inputBuffer, outputBuffer, incomingMidi);

        float maxPeak = 0.0f;
        for (int c = 0; c < outputBuffer.getNumChannels(); ++c) {
            maxPeak = std::max(maxPeak, outputBuffer.getMagnitude(c, 0, outputBuffer.getNumSamples()));
        }
        REQUIRE(maxPeak > 0.001f);
    }

    SECTION("A22-8: Built-in insert editors survive undo version ticks") {
        Track track;
        track.id = "trk_built_in";
        track.name = "Audio Track";
        track.type = TrackType::Audio;

        InsertEffect fx;
        fx.id = "insert_eq_1";
        fx.type = EffectType::EQ;
        fx.isBypassed = false;

        track.inserts.push_back(fx);
        project.tracks.push_back(track);

        mainComp.openBuiltInInsertEditor("trk_built_in", "insert_eq_1");
        REQUIRE(mainComp.openPluginWindowCountForTest() == 1);

        // Turn a knob / dispatch command to tick undo version
        auto setParamCmd = std::make_unique<SetInsertEffectParameterCommand>(engine, "trk_built_in", "insert_eq_1", "peak_gain", 2.0f);
        REQUIRE(undoStack.executeCommand(std::move(setParamCmd), project));

        // Call timerCallback to trigger reconciliation
        mainComp.timerCallback();

        // Built-in editor window must survive the reconciliation tick
        REQUIRE(mainComp.openPluginWindowCountForTest() == 1);
        REQUIRE(mainComp.getPluginWindowForTest("trk_built_in", "insert_eq_1") != nullptr);
    }

    SECTION("A22-25: Bypassed VST plugin insert produces silent DSP output") {
        Track track;
        track.id = "trk_vst_bypass";
        track.name = "Audio Track";
        track.type = TrackType::Audio;

        InsertEffect fx;
        fx.id = "vst_1";
        fx.type = EffectType::VstPlugin;
        fx.pluginName = "Mock Synth";
        fx.pluginPath = "Mock Synth_mock_identifier";
        fx.isBypassed = true; // Bypassed!

        track.inserts.push_back(fx);
        project.tracks.push_back(track);

        syncEngineTracks(project, engine);
        engine.prepareToPlay(44100.0, 256);

        juce::AudioBuffer<float> inputBuffer(2, 256);
        inputBuffer.clear();
        juce::AudioBuffer<float> outputBuffer(2, 256);
        outputBuffer.clear();
        juce::MidiBuffer incomingMidi;

        engine.processBlock(inputBuffer, outputBuffer, incomingMidi);

        // Bypassed plugin must not generate sound
        float maxPeak = 0.0f;
        for (int c = 0; c < outputBuffer.getNumChannels(); ++c) {
            maxPeak = std::max(maxPeak, outputBuffer.getMagnitude(c, 0, outputBuffer.getNumSamples()));
        }
        REQUIRE(maxPeak < 0.0001f);
    }
}
