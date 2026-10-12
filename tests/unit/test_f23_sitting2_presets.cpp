#include <catch2/catch_test_macros.hpp>
#include <state/StateModels.h>
#include <state/EffectMetadata.h>
#include <engine/AudioEngine.h>
#include <state/CommandVocabulary.h>
#include <state/UndoStack.h>
#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_core/juce_core.h>
#include <cmath>
#include <memory>
#include <vector>

#include "TestFixtures.h"

using namespace MusiqueBox;

TEST_CASE("F23 Sitting 2 - Channel Strip Presets Proof Rule 25", "[f23][sitting2]") {
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    engine.prepareToPlay(44100.0, 512);

    ProjectState project;
    Track track;
    track.id = "track_audio_1";
    track.name = "Vocal Track";
    track.type = TrackType::Audio;
    track.isArmed = true;
    track.inputChannel = 0;
    track.volumeDb = 0.0f;
    track.pan = 0.0f;
    project.tracks.push_back(track);

    syncEngineTracks(project, engine);

    SECTION("Available presets discovery lists all six shipped presets") {
        auto presets = getAvailableChannelStripPresets();
        REQUIRE(presets.size() >= 6);

        std::vector<std::string> expectedNames = {
            "Acoustic guitar", "Bass", "Drum bus", "Master — gentle glue", "Vocal — bright", "Vocal — warm"
        };
        for (const auto& expected : expectedNames) {
            bool found = false;
            for (const auto& p : presets) {
                if (p.name == expected) {
                    found = true;
                    break;
                }
            }
            INFO("Checking preset: " << expected);
            REQUIRE(found);
        }
    }

    SECTION("ApplyChannelStripPresetCommand matches preset JSON file field-by-field, alters audio output, and undoes sample-identically") {
        auto presets = getAvailableChannelStripPresets();
        REQUIRE(!presets.empty());

        // Find vocal_bright.json preset
        juce::File presetFile;
        for (const auto& p : presets) {
            if (p.filename == "vocal_bright.json") {
                presetFile = p.file;
                break;
            }
        }
        REQUIRE(presetFile.existsAsFile());

        juce::var parsedJson = juce::JSON::parse(presetFile);
        auto* obj = parsedJson.getDynamicObject();
        REQUIRE(obj != nullptr);

        std::string expectedName = obj->hasProperty("name") ? obj->getProperty("name").toString().toStdString() : "vocal_bright";
        float expectedFader = obj->hasProperty("faderDb") ? static_cast<float>(obj->getProperty("faderDb")) : 0.0f;
        float expectedPan = obj->hasProperty("pan") ? static_cast<float>(obj->getProperty("pan")) : 0.0f;

        // Render block before applying preset
        engine.setPlayheadBeats(0.0);

        juce::AudioBuffer<float> inputBuf(2, 512);
        for (int c = 0; c < 2; ++c) {
            float* ptr = inputBuf.getWritePointer(c);
            for (int s = 0; s < 512; ++s) {
                ptr[s] = 0.5f * std::sin(2.0f * juce::MathConstants<float>::pi * 440.0f * s / 44100.0f);
            }
        }
        juce::AudioBuffer<float> bufferBefore(2, 512);
        bufferBefore.clear();
        juce::MidiBuffer midiEmpty;
        engine.processBlock(inputBuf, bufferBefore, midiEmpty);

        float rmsBefore = bufferBefore.getRMSLevel(0, 0, 512);
        REQUIRE(rmsBefore > 0.001f);

        // Apply preset
        ApplyChannelStripPresetCommand cmd(engine, "track_audio_1", presetFile.getFullPathName().toStdString());
        bool execOk = cmd.execute(project);
        REQUIRE(execOk);

        Track* trackPtr = findTrack(project, "track_audio_1");
        REQUIRE(trackPtr != nullptr);
        REQUIRE(trackPtr->activeChannelStripPreset == expectedName);
        REQUIRE(trackPtr->volumeDb == expectedFader);
        REQUIRE(trackPtr->pan == expectedPan);

        auto* insertsArr = obj->getProperty("inserts").getArray();
        REQUIRE(insertsArr != nullptr);
        REQUIRE(trackPtr->inserts.size() == insertsArr->size());

        for (size_t i = 0; i < insertsArr->size(); ++i) {
            auto* fxObj = (*insertsArr)[static_cast<int>(i)].getDynamicObject();
            REQUIRE(fxObj != nullptr);
            std::string typeStr = fxObj->getProperty("type").toString().toStdString();
            const auto& insertFx = trackPtr->inserts[i];

            if (typeStr == "EQ") REQUIRE(insertFx.type == EffectType::EQ);
            else if (typeStr == "Compressor") REQUIRE(insertFx.type == EffectType::Compressor);
            else if (typeStr == "Reverb") REQUIRE(insertFx.type == EffectType::Reverb);
            else if (typeStr == "Delay") REQUIRE(insertFx.type == EffectType::Delay);
            else if (typeStr == "Chorus") REQUIRE(insertFx.type == EffectType::Chorus);
            else if (typeStr == "Limiter") REQUIRE(insertFx.type == EffectType::Limiter);

            if (fxObj->hasProperty("isBypassed")) {
                REQUIRE(insertFx.isBypassed == static_cast<bool>(fxObj->getProperty("isBypassed")));
            }
        }

        // Render block after applying preset and assert output differs measurably
        engine.setPlayheadBeats(0.0);
        juce::AudioBuffer<float> bufferAfter(2, 512);
        bufferAfter.clear();
        engine.processBlock(inputBuf, bufferAfter, midiEmpty);

        float maxDiff = 0.0f;
        for (int c = 0; c < 2; ++c) {
            const float* pBefore = bufferBefore.getReadPointer(c);
            const float* pAfter = bufferAfter.getReadPointer(c);
            for (int s = 0; s < 512; ++s) {
                float diff = std::abs(pAfter[s] - pBefore[s]);
                if (diff > maxDiff) maxDiff = diff;
            }
        }
        REQUIRE(maxDiff > 0.001f);

        // Undo and assert track state and rendered audio are sample-identical to pre-change render
        bool undoOk = cmd.undo(project);
        REQUIRE(undoOk);

        REQUIRE(trackPtr->inserts.empty());
        REQUIRE(trackPtr->volumeDb == 0.0f);
        REQUIRE(trackPtr->pan == 0.0f);
        REQUIRE(trackPtr->activeChannelStripPreset.empty());

        engine.setPlayheadBeats(0.0);
        juce::AudioBuffer<float> bufferUndone(2, 512);
        bufferUndone.clear();
        engine.processBlock(inputBuf, bufferUndone, midiEmpty);

        float undoDiff = 0.0f;
        for (int c = 0; c < 2; ++c) {
            const float* pBefore = bufferBefore.getReadPointer(c);
            const float* pUndone = bufferUndone.getReadPointer(c);
            for (int s = 0; s < 512; ++s) {
                float diff = std::abs(pUndone[s] - pBefore[s]);
                if (diff > undoDiff) undoDiff = diff;
            }
        }
        REQUIRE(undoDiff < 1e-6f);
    }

    SECTION("Error handling: missing or malformed preset file produces error and leaves track state untouched") {
        Track* trackPtr = findTrack(project, "track_audio_1");
        REQUIRE(trackPtr != nullptr);
        size_t initialInsertsCount = trackPtr->inserts.size();
        float initialVolume = trackPtr->volumeDb;
        float initialPan = trackPtr->pan;

        // Test 1: Missing file
        ApplyChannelStripPresetCommand missingCmd(engine, "track_audio_1", "nonexistent_preset_xyz.json");
        bool missingOk = missingCmd.execute(project);
        REQUIRE_FALSE(missingOk);
        REQUIRE(!missingCmd.getErrorMessage().empty());
        REQUIRE(missingCmd.getErrorMessage().find("not found") != std::string::npos);

        REQUIRE(trackPtr->inserts.size() == initialInsertsCount);
        REQUIRE(trackPtr->volumeDb == initialVolume);
        REQUIRE(trackPtr->pan == initialPan);

        // Test 2: Malformed JSON file
        juce::File tempDir = juce::File::getSpecialLocation(juce::File::tempDirectory);
        juce::File malformedFile = tempDir.getChildFile("malformed_preset_test.json");
        malformedFile.replaceWithText("{ \"name\": \"Malformed\", \"inserts\": [ { invalid json } ] }");

        ApplyChannelStripPresetCommand malformedCmd(engine, "track_audio_1", malformedFile.getFullPathName().toStdString());
        bool malformedOk = malformedCmd.execute(project);
        REQUIRE_FALSE(malformedOk);
        REQUIRE(!malformedCmd.getErrorMessage().empty());
        REQUIRE(malformedCmd.getErrorMessage().find("Malformed JSON") != std::string::npos);

        REQUIRE(trackPtr->inserts.size() == initialInsertsCount);
        REQUIRE(trackPtr->volumeDb == initialVolume);
        REQUIRE(trackPtr->pan == initialPan);

        if (malformedFile.existsAsFile()) malformedFile.deleteFile();
    }
}
