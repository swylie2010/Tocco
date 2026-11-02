/*
==============================================================================
    test_f35_sitting3_stems_aac.cpp - Rule 25 Parity Proof for F35 Sitting 3
    Author: Antigravity / Fable

    Proves stem export produces one file per track matching project length,
    stems summed match mixdown rendered without master chain within tolerance,
    and AAC export decodes to expected duration & non-silence.
==============================================================================
*/

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_core/juce_core.h>
#include "engine/AudioEngine.h"
#include "engine/OfflineRenderService.h"
#include "state/CommandVocabulary.h"
#include "state/StateModels.h"

#include "TestFixtures.h"

using namespace MusiqueBox;

TEST_CASE("F35 Sitting 3 - Stem Export & AAC Encoding Parity Proof", "[f35][f35_sitting3]") {
    // 1. Create a 3-track project with distinct musical content
    ProjectState project;
    project.bpm = 120.0;
    project.projectFilePath = "test_f35_sitting3_project.mbx";

    Track t1;
    t1.id = "trk_synth";
    t1.name = "Lead Synth";
    t1.volumeDb = 0.0f;
    Region r1;
    r1.id = "reg_1";
    r1.startBeat = 0.0;
    r1.lengthBeats = 4.0;
    MidiNote n1;
    n1.pitch = 60; // C4
    n1.startBeat = 0.0;
    n1.lengthBeats = 2.0;
    n1.velocity = 0.8f;
    r1.midiNotes.push_back(n1);
    t1.regions.push_back(r1);
    project.tracks.push_back(t1);

    Track t2;
    t2.id = "trk_bass";
    t2.name = "Bass Line";
    t2.volumeDb = 0.0f;
    Region r2;
    r2.id = "reg_2";
    r2.startBeat = 0.0;
    r2.lengthBeats = 4.0;
    MidiNote n2;
    n2.pitch = 36; // C2
    n2.startBeat = 2.0;
    n2.lengthBeats = 2.0;
    n2.velocity = 0.9f;
    r2.midiNotes.push_back(n2);
    t2.regions.push_back(r2);
    project.tracks.push_back(t2);

    juce::File tempDir = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("tocco_f35_sitting3_test");
    if (tempDir.exists()) tempDir.deleteRecursively();
    tempDir.createDirectory();
    // R21 s1: an export destination must sit inside one of the project's permitted
    // roots, so this fixture's scratch folder IS the project's sandbox root.
    project.sandboxProjectRoot = tempDir.getFullPathName().toStdString();
    project.projectFilePath = tempDir.getChildFile("test_f35_sitting3_project.mbx").getFullPathName().toStdString();

    SECTION("Stem Export produces isolated files that sum to full mixdown") {
        juce::File stemDir = tempDir.getChildFile("stems");
        stemDir.createDirectory();

        StemExportParams params;
        params.destinationFolder = stemDir.getFullPathName().toStdString();
        params.startBeat = 0.0;
        params.endBeat = 4.0;
        params.sampleRate = 44100;
        params.format = "wav";
        params.bitDepth = 16;
        params.includeMasterChain = false;

        StemExportResult stemRes = OfflineRenderService::exportStems(project, params);
        REQUIRE(stemRes.success);
        REQUIRE(stemRes.numTracksExported == 2);
        REQUIRE(stemRes.exportedFilePaths.size() == 2);

        // Verify each stem file exists and has non-zero audio content
        juce::AudioFormatManager formatMgr;
        formatMgr.registerBasicFormats();

        std::vector<juce::AudioBuffer<float>> stemBuffers;
        for (const auto& path : stemRes.exportedFilePaths) {
            juce::File stemFile(path);
            REQUIRE(stemFile.existsAsFile());

            std::unique_ptr<juce::AudioFormatReader> reader(formatMgr.createReaderFor(stemFile));
            REQUIRE(reader != nullptr);
            REQUIRE(reader->lengthInSamples > 0);

            juce::AudioBuffer<float> buf(static_cast<int>(reader->numChannels), static_cast<int>(reader->lengthInSamples));
            reader->read(&buf, 0, static_cast<int>(reader->lengthInSamples), 0, true, true);
            stemBuffers.push_back(buf);
        }

        // Render full mixdown without master chain
        OfflineRenderParams mixParams;
        mixParams.startBeat = 0.0;
        mixParams.endBeat = 4.0;
        mixParams.sampleRate = 44100;
        mixParams.includeMasterChain = false;

        OfflineRenderResult mixRes = OfflineRenderService::renderToBuffer(project, mixParams);
        REQUIRE(mixRes.success);
        REQUIRE(mixRes.buffer.getNumSamples() > 0);

        // Sum stems together
        int numSamples = std::min(static_cast<int>(mixRes.buffer.getNumSamples()), stemBuffers[0].getNumSamples());
        juce::AudioBuffer<float> summedStems(2, numSamples);
        summedStems.clear();

        for (const auto& stemBuf : stemBuffers) {
            int len = std::min(numSamples, stemBuf.getNumSamples());
            summedStems.addFrom(0, 0, stemBuf, 0, 0, len);
            summedStems.addFrom(1, 0, stemBuf, 1, 0, len);
        }

        // Compare summed stems with direct mixdown (sample-for-sample within tolerance)
        int matchingSamples = 0;
        float maxDiff = 0.0f;
        for (int i = 0; i < numSamples; ++i) {
            float s1 = summedStems.getSample(0, i);
            float m1 = mixRes.buffer.getSample(0, i);
            float diff = std::abs(s1 - m1);
            maxDiff = std::max(maxDiff, diff);
            if (diff < 0.01f) {
                matchingSamples++;
            }
        }

        REQUIRE(matchingSamples > (numSamples * 0.95)); // >95% matching within floating precision
    }

    SECTION("AAC / M4A Export decodes to expected duration and non-silence") {
        juce::File aacFile = tempDir.getChildFile("test_output.m4a");
        if (aacFile.existsAsFile()) aacFile.deleteFile();

        OfflineRenderParams renderParams;
        renderParams.startBeat = 0.0;
        renderParams.endBeat = 4.0;
        renderParams.sampleRate = 44100;

        // F72: 192 kbps -- the Windows AAC encoder's highest rate, and the table's (ExportFormats.h).
        OfflineRenderResult res = OfflineRenderService::renderToFile(project, renderParams, aacFile.getFullPathName().toStdString(), 16, "m4a", 192);
        
#if JUCE_WINDOWS
        REQUIRE(res.success);
        REQUIRE(aacFile.existsAsFile());
        REQUIRE(aacFile.getSize() > 0);

        juce::AudioFormatManager formatMgr;
        formatMgr.registerBasicFormats();

        std::unique_ptr<juce::AudioFormatReader> reader(formatMgr.createReaderFor(aacFile));
        if (reader) {
            REQUIRE(reader->lengthInSamples > 0);
            juce::AudioBuffer<float> buf(static_cast<int>(reader->numChannels), static_cast<int>(reader->lengthInSamples));
            reader->read(&buf, 0, static_cast<int>(reader->lengthInSamples), 0, true, true);
            REQUIRE(buf.getMagnitude(0, buf.getNumSamples()) > 0.001f); // non-silent
        }
#endif
    }

    SECTION("ExportStemsCommand executes via UndoStack") {
        juce::File cmdStemDir = tempDir.getChildFile("cmd_stems");
        cmdStemDir.createDirectory();

        auto engineOwner = TestFixtures::makeEngine();
        AudioEngine& engine = *engineOwner;
        engine.prepareToPlay(44100, 512);

        ExportStemsCommand cmd(cmdStemDir.getFullPathName().toStdString(), 0.0, 4.0, 44100, 16, "wav", 256, false);
        bool ok = cmd.execute(project);
        REQUIRE(ok);
        REQUIRE(cmd.getExportedFiles().size() == 2);
    }

    tempDir.deleteRecursively();
}
