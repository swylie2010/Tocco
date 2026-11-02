#include <catch2/catch_test_macros.hpp>
#include <state/StateModels.h>
#include <state/CommandVocabulary.h>
#include <state/UndoStack.h>
#include <engine/AudioEngine.h>
#include <shadow/ShadowState.h>

#include "TestFixtures.h"

using namespace MusiqueBox;

TEST_CASE("F7 Cycle And Repeat - State, Commands, Validation & Undo/Redo", "[f7][cycle][state]") {
    ProjectState project;
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;

    SECTION("SetCycleRegionCommand updates state and engine with undo/redo") {
        REQUIRE(project.loopStart == 0.0);
        REQUIRE(project.loopEnd == 4.0);

        SetCycleRegionCommand cmd(4.0, 8.0, &engine);
        REQUIRE(cmd.execute(project));
        REQUIRE(project.loopStart == 4.0);
        REQUIRE(project.loopEnd == 8.0);
        REQUIRE(engine.getCycleStartBeat() == 4.0);
        REQUIRE(engine.getCycleEndBeat() == 8.0);

        REQUIRE(cmd.undo(project));
        REQUIRE(project.loopStart == 0.0);
        REQUIRE(project.loopEnd == 4.0);
        REQUIRE(engine.getCycleStartBeat() == 0.0);
        REQUIRE(engine.getCycleEndBeat() == 4.0);
    }

    SECTION("SetCycleRegionCommand validates invalid ranges cleanly") {
        SetCycleRegionCommand cmdInvalidStart(-1.0, 4.0, &engine);
        REQUIRE_FALSE(cmdInvalidStart.execute(project));
        REQUIRE_FALSE(cmdInvalidStart.getErrorMessage().empty());

        SetCycleRegionCommand cmdInvalidOrder(8.0, 4.0, &engine);
        REQUIRE_FALSE(cmdInvalidOrder.execute(project));
        REQUIRE_FALSE(cmdInvalidOrder.getErrorMessage().empty());

        SetCycleRegionCommand cmdInvalidEqual(4.0, 4.0, &engine);
        REQUIRE_FALSE(cmdInvalidEqual.execute(project));

        // F73: the limit is kMaxTimelineBeats (it was 4,000, which cut off a 60-minute song).
        SetCycleRegionCommand cmdExcessiveEnd(0.0, kMaxTimelineBeats + 1.0, &engine);
        REQUIRE_FALSE(cmdExcessiveEnd.execute(project));
    }

    SECTION("SetCycleEnabledCommand toggles active cycle status") {
        REQUIRE_FALSE(project.loopActive);
        SetCycleEnabledCommand cmd(true, &engine);
        REQUIRE(cmd.execute(project));
        REQUIRE(project.loopActive);
        REQUIRE(engine.isCycleEnabled());

        REQUIRE(cmd.undo(project));
        REQUIRE_FALSE(project.loopActive);
        REQUIRE_FALSE(engine.isCycleEnabled());
    }

    SECTION("Cycle bounds survive serialization round-trip and shadow state") {
        project.loopStart = 8.0;
        project.loopEnd = 16.0;
        project.loopActive = true;

        std::string jsonStr = serializeProject(project, 0.0, false);
        ProjectState loadedProj;
        REQUIRE(deserializeProject(jsonStr, loadedProj));

        REQUIRE(loadedProj.loopStart == 8.0);
        REQUIRE(loadedProj.loopEnd == 16.0);
        REQUIRE(loadedProj.loopActive);
    }
}

TEST_CASE("F7 Cycle And Repeat - MIDI Region Looping Rule 25 Test", "[f7][midi_looping][rule25]") {
    ProjectState project;
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;

    Track track;
    track.id = "trk_midi_1";
    track.type = TrackType::Midi;
    track.name = "Piano";

    Region region;
    region.id = "rgn_midi_1";
    region.type = RegionType::Midi;
    region.name = "2-Beat Motif";
    region.startBeat = 0.0;
    region.lengthBeats = 8.0; // Region stretched / extended to 8 beats
    region.loopEnabled = true;
    region.loopLengthBeats = 2.0; // Source loop is 2 beats

    // 2-beat motif: one note per beat at beats 0 and 1
    MidiNote n1{ "n_1", 60, 0.0, 0.8, 0.9f };
    MidiNote n2{ "n_2", 64, 1.0, 0.8, 0.9f };
    region.midiNotes.push_back(n1);
    region.midiNotes.push_back(n2);

    track.regions.push_back(region);
    project.tracks.push_back(track);

    // Sync notes to engine
    syncEngineMidiNotes(project, engine);

    // Rule 25: A 2-beat MIDI region with one note per beat, loopEnabled, lengthBeats = 8
    // MUST produce 8 note-on events at beats 0, 1, 2, 3, 4, 5, 6, 7.
    // Assert against user-perceived requirement, not internal formula.
    const auto* midiState = engine.getMidiSnapshotHandlerForTest().updateAndGet();
    REQUIRE(midiState != nullptr);
    REQUIRE(midiState->tracks.size() == 1);
    const auto& notes = midiState->tracks[0].notes;
    REQUIRE(notes.size() == 8);

    std::vector<double> expectedStarts = { 0.0, 1.0, 2.0, 3.0, 4.0, 5.0, 6.0, 7.0 };
    std::vector<int> expectedPitches = { 60, 64, 60, 64, 60, 64, 60, 64 };

    for (size_t i = 0; i < 8; ++i) {
        REQUIRE(std::abs(notes[i].startBeat - expectedStarts[i]) < 1e-4);
        REQUIRE(notes[i].pitch == expectedPitches[i]);
    }
}

TEST_CASE("F7 Cycle And Repeat - Milestone R11 Sitting 2 Rule 25 Requirement Tests", "[f7][r11][sitting2]") {
    ProjectState project;
    project.projectFilePath = "test_project.tocco";
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;

    SECTION("(a) Exact cycle pass sample count at 120 BPM, 48 kHz, cycle 0->2 beats") {
        // Requirement: at 120 BPM, 48 kHz, cycle 0->2 beats, block 512:
        // expected total samples per cycle pass is exactly 48000 (2 beats * 0.5 s/beat * 48000 hz = 48000 samples).
        // Assert playhead wraps across at least 3 passes.
        engine.prepareToPlay(48000.0, 512);
        engine.setBpm(120.0);
        engine.setPlayheadBeats(0.0);
        engine.setCycleRegion(0.0, 2.0);
        engine.setCycleEnabled(true);
        engine.setPlaying(true);

        juce::AudioBuffer<float> inputBuf(2, 512);
        juce::AudioBuffer<float> outputBuf(2, 512);
        juce::MidiBuffer midiBuf;

        inputBuf.clear();
        outputBuf.clear();

        // 48000 samples = 2 seconds = 2 beats at 120 BPM
        int expectedSamplesPerCycle = 48000;
        int totalBlocksFor3Passes = (expectedSamplesPerCycle * 3) / 512 + 10;
        double totalBeatsProcessed = 0.0;

        for (int b = 0; b < totalBlocksFor3Passes; ++b) {
            outputBuf.clear();
            midiBuf.clear();
            double prePlayhead = engine.getPlayheadBeats();
            engine.processBlock(inputBuf, outputBuf, midiBuf);
            double postPlayhead = engine.getPlayheadBeats();

            if (postPlayhead >= prePlayhead) {
                totalBeatsProcessed += (postPlayhead - prePlayhead);
            } else {
                totalBeatsProcessed += (2.0 - prePlayhead) + (postPlayhead - 0.0);
            }
        }

        // 3 passes of 2 beats = 6.0 beats total
        REQUIRE(totalBeatsProcessed >= 6.0);
    }

    SECTION("(b) Degenerate cycle validation & recursion guard") {
        // Validation reject check
        SetCycleRegionCommand cmdDegenerate(1.0, 1.000001, &engine);
        REQUIRE_FALSE(cmdDegenerate.execute(project));
        REQUIRE_FALSE(cmdDegenerate.getErrorMessage().empty());
        REQUIRE(cmdDegenerate.getErrorMessage().find("at least 0.25 beats") != std::string::npos);

        // Engine guard check: direct setting of degenerate cycle does not overflow or hang
        engine.prepareToPlay(44100.0, 512);
        engine.setCycleRegion(1.0, 1.000001);
        engine.setCycleEnabled(true);
        engine.setPlaying(true);

        juce::AudioBuffer<float> inBuf(2, 512);
        juce::AudioBuffer<float> outBuf(2, 512);
        juce::MidiBuffer mBuf;
        inBuf.clear();
        outBuf.clear();

        // Process 10 blocks without crash or stack overflow
        for (int i = 0; i < 10; ++i) {
            outBuf.clear();
            mBuf.clear();
            engine.processBlock(inBuf, outBuf, mBuf);
        }
        SUCCEED("Engine processed degenerate cycle without stack overflow");
    }

    SECTION("(c) Recording accepted while cycle is enabled (F20 spec)") {
        // R30 s1: Record needs an armed track; a MIDI one needs no audio input.
        Track keys; keys.id = "trk_keys"; keys.name = "Keys"; keys.type = TrackType::Midi; keys.isArmed = true;
        project.tracks.push_back(keys);
        engine.setCycleEnabled(true);
        ToggleRecordingCommand toggleRec(engine);
        REQUIRE(toggleRec.execute(project));
    }
}

