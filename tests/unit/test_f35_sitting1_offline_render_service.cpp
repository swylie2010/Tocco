/*
==============================================================================
    test_f35_sitting1_offline_render_service.cpp
    Milestone F35 Sitting 1 — Unified Offline Rendering Service & Parity Proof
==============================================================================
*/

#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>
#include <state/StateModels.h>
#include <state/CommandVocabulary.h>
#include <engine/AudioEngine.h>
#include <engine/OfflineRenderService.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <cmath>

#include "TestFixtures.h"

using namespace MusiqueBox;
using Catch::Approx;

TEST_CASE("F35 Sitting 1 - OfflineRenderService Parity Proof, Temp Safety & Progress", "[f35][render][sitting1]") {
    juce::File tempDir = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("ToccoTest_F35_Sitting1");
    if (tempDir.exists()) tempDir.deleteRecursively();
    tempDir.createDirectory();

    ProjectState project;
    project.bpm = 120.0;
    project.projectFilePath = tempDir.getChildFile("test_f35_project.tocco").getFullPathName().toStdString();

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
    track.id = "trk_audio_1";
    track.name = "Synthesizer";
    track.type = TrackType::Audio;
    track.volumeDb = 0.0f;
    track.pan = 0.0f;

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

    SECTION("Rule 25 Proof: Offline render to buffer matches live callback signal") {
        OfflineRenderParams params;
        params.startBeat = 0.0;
        params.endBeat = 4.0;
        params.sampleRate = sampleRate;

        OfflineRenderResult res = OfflineRenderService::renderToBuffer(project, params);
        REQUIRE(res.success);
        REQUIRE(res.buffer.getNumSamples() > 0);
        REQUIRE(res.peakMagnitude > 0.1f);

        // Run live engine over identical timeline beat range
        auto liveEngineOwner = TestFixtures::makeEngine();
        AudioEngine& liveEngine = *liveEngineOwner;
        liveEngine.prepareToPlay(sampleRate, 512);
        liveEngine.setBpm(project.bpm);
        liveEngine.setMasterVolumeDb(project.masterVolumeDb);
        std::string errStr;
        REQUIRE(syncEngineTracks(project, liveEngine, &errStr));
        syncEngineMidiNotes(project, liveEngine);
        liveEngine.setTestOscillatorFrequency(0.0f);
        liveEngine.setPlayheadBeats(0.0);
        liveEngine.setPlaying(true);

        juce::AudioBuffer<float> liveInput(2, 512);
        liveInput.clear();
        juce::AudioBuffer<float> liveBlock(2, 512);
        juce::MidiBuffer midiBuf;

        juce::AudioBuffer<float> liveBuffer(2, res.buffer.getNumSamples());
        liveBuffer.clear();

        int liveWritePos = 0;
        double currentBeat = 0.0;
        while (currentBeat < 4.0 && liveWritePos < liveBuffer.getNumSamples()) {
            liveEngine.processBlock(liveInput, liveBlock, midiBuf);
            int samplesToCopy = std::min(512, liveBuffer.getNumSamples() - liveWritePos);
            liveBuffer.copyFrom(0, liveWritePos, liveBlock, 0, 0, samplesToCopy);
            liveBuffer.copyFrom(1, liveWritePos, liveBlock, 1, 0, samplesToCopy);
            liveWritePos += samplesToCopy;
            currentBeat = liveEngine.getPlayheadBeats();
        }

        // Compare offline buffer vs live callback buffer
        int checkSamples = std::min(static_cast<int>(res.buffer.getNumSamples()), liveWritePos);
        REQUIRE(checkSamples > 0);
        for (int i = 0; i < checkSamples; ++i) {
            float offSample = res.buffer.getSample(0, i);
            float liveSample = liveBuffer.getSample(0, i);
            REQUIRE(offSample == Approx(liveSample).margin(1e-4f));
        }
    }

    SECTION("Render to file creates valid destination and handles atomic temp safety") {
        juce::File outFile = tempDir.getChildFile("export_test.wav");
        std::string outPath = outFile.getFullPathName().toStdString();

        OfflineRenderParams params;
        params.startBeat = 0.0;
        params.endBeat = 4.0;

        float lastProgress = 0.0f;
        params.onProgress = [&](float p) {
            REQUIRE(p >= lastProgress);
            lastProgress = p;
        };

        OfflineRenderResult res = OfflineRenderService::renderToFile(project, params, outPath, 16, "wav");
        REQUIRE(res.success);
        REQUIRE(outFile.existsAsFile());
        REQUIRE(outFile.getSize() > 0);
        REQUIRE(lastProgress == 1.0f);

        // Temp file must be cleaned up cleanly
        juce::File tempFile = tempDir.getChildFile("export_test.render.tmp.wav");
        REQUIRE_FALSE(tempFile.existsAsFile());
    }

    SECTION("Cancelled render cleans up temp files and leaves target intact") {
        juce::File outFile = tempDir.getChildFile("cancel_test.wav");
        outFile.replaceWithText("existing content");
        std::string outPath = outFile.getFullPathName().toStdString();

        OfflineRenderParams params;
        params.startBeat = 0.0;
        params.endBeat = 4.0;
        params.isCancelled = []() { return true; }; // Cancel immediately

        OfflineRenderResult res = OfflineRenderService::renderToFile(project, params, outPath, 16, "wav");
        REQUIRE_FALSE(res.success);
        REQUIRE(res.errorMessage == "Render cancelled by user.");

        juce::File tempFile = tempDir.getChildFile("cancel_test.render.tmp.wav");
        REQUIRE_FALSE(tempFile.existsAsFile());
        REQUIRE(outFile.existsAsFile());
        REQUIRE(outFile.loadFileAsString().toStdString() == "existing content");
    }

    SECTION("F53 review: memory running out part-way through an export leaves no half-written file") {
        // A real refusal throws std::bad_alloc from deep inside the work; the job
        // queue catches it, so renderToFile's own failure branch never runs.
        // Thrown from the progress callback so blocks are already on disk.
        juce::File outFile = tempDir.getChildFile("oom_test.wav");
        outFile.replaceWithText("existing content");
        std::string outPath = outFile.getFullPathName().toStdString();

        OfflineRenderParams params;
        params.startBeat = 0.0;
        params.endBeat = 4.0;
        int calls = 0;
        params.onProgress = [&calls](float) { if (++calls == 3) throw std::bad_alloc(); };

        REQUIRE_THROWS_AS(OfflineRenderService::renderToFile(project, params, outPath, 16, "wav"), std::bad_alloc);
        REQUIRE(calls == 3);
        REQUIRE_FALSE(tempDir.getChildFile("oom_test.render.tmp.wav").existsAsFile());
        REQUIRE(outFile.loadFileAsString().toStdString() == "existing content");
    }

    tempDir.deleteRecursively();
}
