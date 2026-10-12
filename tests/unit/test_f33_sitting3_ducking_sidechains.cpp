#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>
#include <state/StateModels.h>
#include <state/CommandVocabulary.h>
#include <engine/AudioEngine.h>
#include <shadow/ShadowState.h>

#include "TestFixtures.h"

using namespace MusiqueBox;
using Catch::Approx;

TEST_CASE("F33 Sitting 3 - Sidechain Cycle Refusal by Track Name", "[f33][sidechain][cycle]") {
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    UndoStack undoStack;
    ProjectState project;

    Track tr1; tr1.id = "track_vocal"; tr1.name = "Vocal";
    Track tr2; tr2.id = "track_drums"; tr2.name = "Drums";
    project.tracks.push_back(tr1);
    project.tracks.push_back(tr2);

    // Add compressor insert to Vocal
    InsertEffect comp1;
    comp1.id = "comp_vocal";
    comp1.type = EffectType::Compressor;
    project.tracks[0].inserts.push_back(comp1);

    // Vocal sidechained to Drums
    SetSidechainSourceCommand cmd1(engine, "track_vocal", 0, "track_drums");
    bool ok1 = undoStack.executeCommand(std::make_unique<SetSidechainSourceCommand>(cmd1), project);
    REQUIRE(ok1);
    REQUIRE(project.tracks[0].inserts[0].sidechainTrackId == "track_drums");

    // Add compressor insert to Drums
    InsertEffect comp2;
    comp2.id = "comp_drums";
    comp2.type = EffectType::Compressor;
    project.tracks[1].inserts.push_back(comp2);

    // Try setting Drums sidechained back to Vocal (forms loop: Vocal -> Drums -> Vocal)
    SetSidechainSourceCommand cmd2(engine, "track_drums", 0, "track_vocal");
    bool ok2 = undoStack.executeCommand(std::make_unique<SetSidechainSourceCommand>(cmd2), project);
    REQUIRE_FALSE(ok2);

    std::string err = undoStack.getLastErrorMsg();
    REQUIRE(err.find("Sidechain cycle detected") != std::string::npos);
    REQUIRE(err.find("Vocal") != std::string::npos);
    REQUIRE(err.find("Drums") != std::string::npos);
}

TEST_CASE("F33 Sitting 3 - Ducking DSP Level Drop Proof", "[f33][ducking][dsp]") {
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    engine.prepareToPlay(44100.0, 512);

    // Track 1: Drums (loud source)
    ProcessedTrackInfo ptDrums;
    ptDrums.id = "trk_drums";
    ptDrums.type = TrackType::Audio;
    ptDrums.volumeDb = 0.0f;
    ptDrums.meterIndex = 0;
    ptDrums.isArmed = true;
    ptDrums.inputChannel = 0;

    // Track 2: Bass (ducked track, steady tone)
    ProcessedTrackInfo ptBass;
    ptBass.id = "trk_bass";
    ptBass.type = TrackType::Audio;
    ptBass.volumeDb = 0.0f;
    ptBass.meterIndex = 1;
    ptBass.isArmed = true;
    ptBass.inputChannel = 0;

    ProcessedInsert scComp;
    scComp.id = "duck_comp";
    scComp.type = EffectType::Compressor;
    scComp.sidechainTrackId = "trk_drums";
    scComp.compThreshold = -12.0f;
    scComp.compRatio = 4.0f;
    scComp.compAttack = 2.0f;
    scComp.compRelease = 50.0f;
    scComp.parameters["threshold"] = -12.0f;
    scComp.parameters["ratio"] = 4.0f;
    scComp.parameters["attack"] = 2.0f;
    scComp.parameters["release"] = 50.0f;
    ptBass.inserts.push_back(scComp);

    ProcessedTrackListState tracksState;
    tracksState.tracks.push_back(ptDrums);
    tracksState.tracks.push_back(ptBass);

    // 1) Process first block with SILENT drums and 0.5 amplitude steady bass tone
    juce::AudioBuffer<float> drumsIn(2, 512);
    juce::AudioBuffer<float> drumsOut(2, 512);
    juce::AudioBuffer<float> bassIn(2, 512);
    juce::AudioBuffer<float> bassOut(2, 512);

    drumsIn.clear();
    for (int i = 0; i < 512; ++i) {
        bassIn.setSample(0, i, 0.5f);
        bassIn.setSample(1, i, 0.5f);
    }

    engine.renderSingleTrackForTest(ptDrums, tracksState, drumsIn, drumsOut, 0.0, 512, drumsOut, false);
    engine.renderSingleTrackForTest(ptBass, tracksState, bassIn, bassOut, 0.0, 512, bassOut, false);

    float silentSourceBassPeak = bassOut.getMagnitude(0, 512);

    // 2) Process second block with LOUD drums (0.9 amplitude) and steady bass tone (0.5 amplitude)
    for (int i = 0; i < 512; ++i) {
        drumsIn.setSample(0, i, 0.9f);
        drumsIn.setSample(1, i, 0.9f);
        bassIn.setSample(0, i, 0.5f);
        bassIn.setSample(1, i, 0.5f);
    }

    engine.renderSingleTrackForTest(ptDrums, tracksState, drumsIn, drumsOut, 0.0, 512, drumsOut, false);
    engine.renderSingleTrackForTest(ptBass, tracksState, bassIn, bassOut, 0.0, 512, bassOut, false);

    float loudSourceBassPeak = bassOut.getMagnitude(0, 512);

    // Assert tone's level dropped significantly when the duck source was loud
    REQUIRE(silentSourceBassPeak > 0.4f);
    REQUIRE(loudSourceBassPeak < silentSourceBassPeak * 0.85f);
}

TEST_CASE("F33 Sitting 3 - SetDuckingCommand Auto-Configuration & Undo/Redo", "[f33][ducking][command]") {
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    UndoStack undoStack;
    ProjectState project;

    Track tr1; tr1.id = "vocal_lead"; tr1.name = "Vocal Lead";
    Track tr2; tr2.id = "synth_pad"; tr2.name = "Synth Pad";
    project.tracks.push_back(tr1);
    project.tracks.push_back(tr2);

    // F33c s2: the two bool ARGUMENTS below were transposed -- this file was
    // written against the inverted call sites the sitting removed, and asked for
    // (isDucked=true, isDuckSource=false) while requiring isDuckSource. What is
    // expected has not been touched; what is passed in now says what the case
    // has always claimed to be testing. The constructor's order is
    // (trackId, isDucked, isDuckSource, sourceTrackId).

    // Set Vocal Lead as duck source
    bool ok1 = undoStack.executeCommand(std::make_unique<SetDuckingCommand>(engine, "vocal_lead", false, true, ""), project);
    REQUIRE(ok1);
    REQUIRE(project.tracks[0].isDuckSource);

    // Set Synth Pad to duck when Vocal Lead plays
    bool ok2 = undoStack.executeCommand(std::make_unique<SetDuckingCommand>(engine, "synth_pad", true, false, "vocal_lead"), project);
    REQUIRE(ok2);
    REQUIRE(project.tracks[1].isDucked);
    REQUIRE(project.tracks[1].duckSourceTrackId == "vocal_lead");
    REQUIRE(project.tracks[1].inserts.size() == 1);
    REQUIRE(project.tracks[1].inserts[0].type == EffectType::Compressor);
    REQUIRE(project.tracks[1].inserts[0].sidechainTrackId == "vocal_lead");

    // Undo
    REQUIRE(undoStack.undo(project));
    REQUIRE_FALSE(project.tracks[1].isDucked);
    REQUIRE(project.tracks[1].inserts.empty());

    // Redo
    REQUIRE(undoStack.redo(project));
    REQUIRE(project.tracks[1].isDucked);
    REQUIRE(project.tracks[1].inserts.size() == 1);
    REQUIRE(project.tracks[1].inserts[0].sidechainTrackId == "vocal_lead");
}

TEST_CASE("F33 Sitting 3 - Sidechain Serialization Round-trip", "[f33][sidechain][serialization]") {
    ProjectState project;

    Track tr1;
    tr1.id = "trk_src";
    tr1.name = "Kick";
    tr1.isDuckSource = true;

    Track tr2;
    tr2.id = "trk_dst";
    tr2.name = "Bass";
    tr2.isDucked = true;
    tr2.duckSourceTrackId = "trk_src";

    InsertEffect comp;
    comp.id = "sidechain_comp";
    comp.type = EffectType::Compressor;
    comp.sidechainTrackId = "trk_src";
    tr2.inserts.push_back(comp);

    project.tracks.push_back(tr1);
    project.tracks.push_back(tr2);

    std::string jsonStr = serializeProject(project, 0.0, false);
    REQUIRE_FALSE(jsonStr.empty());

    ProjectState restored;
    REQUIRE(deserializeProject(jsonStr, restored));
    REQUIRE(restored.tracks.size() == 2);
    REQUIRE(restored.tracks[0].isDuckSource);
    REQUIRE(restored.tracks[1].isDucked);
    REQUIRE(restored.tracks[1].duckSourceTrackId == "trk_src");
    REQUIRE(restored.tracks[1].inserts.size() == 1);
    REQUIRE(restored.tracks[1].inserts[0].sidechainTrackId == "trk_src");
}
