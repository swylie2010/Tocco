/*
==============================================================================
    test_f35_sitting2_freeze_cpu.cpp
    Milestone F35 Sitting 2 — Track Freeze System, Named Refusal & CPU Meter Proof
==============================================================================
*/

#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>
#include <state/StateModels.h>
#include <state/CommandVocabulary.h>
#include <engine/AudioEngine.h>
#include <engine/OfflineRenderService.h>
#include <shadow/ShadowState.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <cmath>

#include "TestFixtures.h"

using namespace MusiqueBox;
using Catch::Approx;

TEST_CASE("F35 Sitting 2 - Track Freeze Render Parity, Named Refusal, Save/Load & CPU Meter", "[f35][freeze][sitting2]") {
    juce::File tempDir = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("ToccoTest_F35_Sitting2");
    if (tempDir.exists()) tempDir.deleteRecursively();
    tempDir.createDirectory();

    ProjectState project;
    project.bpm = 120.0;
    project.projectFilePath = tempDir.getChildFile("test_f35_s2_project.tocco").getFullPathName().toStdString();

    juce::File recDir = tempDir.getChildFile("recorded_audio");
    recDir.createDirectory();

    std::string wavPath = recDir.getChildFile("synth_test.wav").getFullPathName().toStdString();
    int sampleRate = 44100;
    int numSamples = sampleRate * 2; // 2 seconds = 4 beats at 120 BPM

    {
        juce::File origFile(wavPath);
        auto fileStream = std::make_unique<juce::FileOutputStream>(origFile);
        juce::WavAudioFormat wavFormat;
        auto writer = std::unique_ptr<juce::AudioFormatWriter>(wavFormat.createWriterFor(fileStream.release(), sampleRate, 1, 16, {}, 0));
        REQUIRE(writer != nullptr);

        juce::AudioBuffer<float> buf(1, numSamples);
        for (int s = 0; s < numSamples; ++s) {
            buf.setSample(0, s, 0.4f * std::sin(2.0f * juce::MathConstants<float>::pi * 440.0f * s / sampleRate));
        }
        writer->writeFromAudioSampleBuffer(buf, 0, numSamples);
        writer.reset();
    }

    Track track;
    track.id = "trk_synth_1";
    track.name = "Synthesizer";
    track.type = TrackType::Audio;
    track.volumeDb = 0.0f;
    track.pan = 0.0f;

    // Add insert effect plugin (e.g. Compressor)
    InsertEffect fx;
    fx.id = "fx_comp_1";
    fx.type = EffectType::Compressor;
    fx.parameters["threshold_db"] = -10.0f;
    fx.parameters["ratio"] = 4.0f;
    track.inserts.push_back(fx);

    Region region;
    region.id = "rgn_synth_1";
    region.type = RegionType::Audio;
    region.name = "Synth Region";
    region.startBeat = 0.0;
    region.lengthBeats = 4.0;
    region.fileReference = wavPath;

    Take take;
    take.takeId = "take_synth_1";
    take.fileReference = wavPath;
    region.takes.push_back(take);
    region.activeTakeId = "take_synth_1";

    track.regions.push_back(region);
    project.tracks.push_back(track);

    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    engine.prepareToPlay(sampleRate, 512);
    engine.setBpm(project.bpm);

    SECTION("Rule 25 Proof: Freezing a track changes nothing you can hear (sample-for-sample match)") {
        OfflineRenderParams params;
        params.startBeat = 0.0;
        params.endBeat = 4.0;
        params.sampleRate = sampleRate;

        // Render unfrozen (live processing path)
        OfflineRenderResult resUnfrozen = OfflineRenderService::renderToBuffer(project, params);
        REQUIRE(resUnfrozen.success);
        REQUIRE(resUnfrozen.buffer.getNumSamples() > 0);

        // Freeze track via command
        FreezeTrackCommand freezeCmd(engine, track.id);
        REQUIRE(freezeCmd.execute(project));
        REQUIRE(project.tracks[0].isFrozen);
        REQUIRE(!project.tracks[0].frozenFileReference.empty());
        REQUIRE(resolveAssetPath(project.tracks[0].frozenFileReference, project).existsAsFile());

        // Render frozen (frozen file playback path)
        OfflineRenderResult resFrozen = OfflineRenderService::renderToBuffer(project, params);
        REQUIRE(resFrozen.success);
        REQUIRE(resFrozen.buffer.getNumSamples() == resUnfrozen.buffer.getNumSamples());

        // Assert sample-for-sample parity between unfrozen and frozen rendering
        int nSamples = resFrozen.buffer.getNumSamples();
        int nChannels = std::min(resFrozen.buffer.getNumChannels(), resUnfrozen.buffer.getNumChannels());
        int matchCount = 0;
        for (int ch = 0; ch < nChannels; ++ch) {
            const float* sUnfrozen = resUnfrozen.buffer.getReadPointer(ch);
            const float* sFrozen = resFrozen.buffer.getReadPointer(ch);
            for (int i = 0; i < nSamples; ++i) {
                if (std::abs(sUnfrozen[i] - sFrozen[i]) < 1e-3f) {
                    matchCount++;
                }
            }
        }
        REQUIRE(matchCount == nSamples * nChannels);

        // Unfreeze track via command
        UnfreezeTrackCommand unfreezeCmd(engine, track.id);
        REQUIRE(unfreezeCmd.execute(project));
        REQUIRE(!project.tracks[0].isFrozen);
        REQUIRE(project.tracks[0].frozenFileReference.empty());

        // Render unfrozen again and verify match
        OfflineRenderResult resRestored = OfflineRenderService::renderToBuffer(project, params);
        REQUIRE(resRestored.success);
        REQUIRE(resRestored.peakMagnitude == Approx(resUnfrozen.peakMagnitude).margin(1e-4f));

        REQUIRE(unfreezeCmd.undo(project));
        REQUIRE(project.tracks[0].isFrozen);
        REQUIRE(!project.tracks[0].frozenFileReference.empty());
    }

    SECTION("Edit attempt on a frozen track produces named refusal text") {
        FreezeTrackCommand freezeCmd(engine, track.id);
        REQUIRE(freezeCmd.execute(project));

        MoveRegionCommand moveCmd("rgn_synth_1", "trk_synth_1", 2.0);
        bool executed = moveCmd.execute(project);
        REQUIRE(!executed);
        std::string err = moveCmd.getErrorMessage();
        REQUIRE(err.find("is frozen and cannot be edited") != std::string::npos);
    }

    SECTION("Freeze state and file reference survive save/load and the project folder MOVING") {
        FreezeTrackCommand freezeCmd(engine, track.id);
        REQUIRE(freezeCmd.execute(project));

        // R22 s1 rule 6. What stood here compared
        //   loadedProj.tracks[0].frozenFileReference
        // against
        //   project.tracks[0].frozenFileReference
        // -- two absolute strings, in memory, on one machine. It asserted nothing
        // about portability and could not fail. The requirement is that the
        // reference is RELATIVE and still resolves after the folder has moved, so
        // that is what is asserted, and it was made to pass by building the thing.
        const std::string frozenRef = project.tracks[0].frozenFileReference;
        REQUIRE_FALSE(frozenRef.empty());
        REQUIRE_FALSE(juce::File::isAbsolutePath(juce::String(frozenRef)));

        std::string serialized = serializeProject(project, 0.0, false);
        REQUIRE(!serialized.empty());
        juce::File projFile(juce::String(project.projectFilePath));
        REQUIRE(projFile.replaceWithText(juce::String(serialized)));

        juce::File movedDir = tempDir.getParentDirectory().getChildFile("ToccoTest_F35_Sitting2_Moved");
        if (movedDir.exists()) movedDir.deleteRecursively();
        REQUIRE(tempDir.copyDirectoryTo(movedDir));

        ProjectState loadedProj;
        LoadProjectCommand load(movedDir.getChildFile(projFile.getFileName()).getFullPathName().toStdString());
        REQUIRE(load.execute(loadedProj));
        REQUIRE(loadedProj.tracks.size() == 1);
        REQUIRE(loadedProj.tracks[0].isFrozen);
        REQUIRE(loadedProj.tracks[0].frozenFileReference == frozenRef);
        REQUIRE(resolveAssetPath(loadedProj.tracks[0].frozenFileReference, loadedProj).existsAsFile());
        movedDir.deleteRecursively();
    }

    SECTION("CPU load from AudioEngine is non-negative and queryable") {
        double load = engine.getCpuLoad();
        REQUIRE(load >= 0.0);
    }

    if (tempDir.exists()) tempDir.deleteRecursively();
}
