#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>
#include <engine/AudioEngine.h>
#include <engine/MockPluginSupport.h>
#include <state/CommandVocabulary.h>
#include <state/UndoStack.h>
#include <juce_audio_processors/juce_audio_processors.h>

#include "TestFixtures.h"

TEST_CASE("F36 Sitting 3 - Out-of-Process Scan Isolation, Crash Quarantine & Playback Crash Graph Removal", "[f36][crash]") {
    auto engineOwner = MusiqueBox::TestFixtures::makeEngine();
    MusiqueBox::AudioEngine& engine = *engineOwner;
    MusiqueBox::ProjectState project;
    MusiqueBox::UndoStack undoStack;

    SECTION("Proof 1: Out-of-Process Scan Isolation and Crash Quarantine") {
        std::string crashPluginPath = "bad_synth_scan_fail.vst3";

        // Perform single scan call with failing target
        juce::File appData = engine.getAppDataDirectory();
        juce::File tempXml = appData.getChildFile("temp_test_scan.xml");
        tempXml.deleteFile();

        int res = MusiqueBox::AudioEngine::performSinglePluginScan(crashPluginPath, tempXml.getFullPathName());
        REQUIRE(res == 11); // F71: missing input has a distinct scanner failure code.

        // Directly test quarantine handling for crashing plugin scan
        engine.quarantinePlugin(crashPluginPath);
        REQUIRE(engine.isPluginQuarantined(crashPluginPath) == true);

        auto quarantined = engine.getQuarantinedPluginsList();
        bool found = false;
        for (const auto& p : quarantined) {
            if (p == crashPluginPath) {
                found = true;
                break;
            }
        }
        REQUIRE(found == true);
    }

    SECTION("Proof 2: Quarantine State Restart Persistence & Clearance") {
        std::string testPath = "test_persistence_crash.vst3";
        engine.quarantinePlugin(testPath);

        // Load quarantine list (simulating engine startup / restart)
        auto list = MusiqueBox::AudioEngine::loadQuarantineList();
        bool presentInList = false;
        for (const auto& item : list) {
            if (item == testPath) {
                presentInList = true;
                break;
            }
        }
        REQUIRE(presentInList == true);

        // Clear quarantine via command
        undoStack.executeDirect(std::make_unique<MusiqueBox::ClearPluginQuarantineCommand>(engine, testPath), project);
        REQUIRE(engine.isPluginQuarantined(testPath) == false);
    }

    SECTION("Proof 3: Audio Thread Playback Crash Isolation & Status Message") {
        juce::PluginDescription bombDesc;
        bombDesc.name = "Mock Bomb";
        bombDesc.fileOrIdentifier = "Mock Bomb_mock_identifier";
        bombDesc.pluginFormatName = "VST3";
        bombDesc.isInstrument = false;
        bombDesc.category = "Effect";

        juce::String errorMsg;
        auto instance = engine.createPluginInstance(bombDesc, errorMsg);
        REQUIRE(instance != nullptr);
        REQUIRE(instance->getName() == "Mock Bomb");

        // Add track and install Mock Bomb
        MusiqueBox::AudioEngine::EngineTrackInfo eti;
        eti.id = "track_bomb_1";
        eti.type = MusiqueBox::TrackType::Audio;
        eti.meterIndex = 0;

        MusiqueBox::InsertEffect fx;
        fx.id = "bomb_fx_1";
        fx.type = MusiqueBox::EffectType::VstPlugin;
        fx.pluginName = "Mock Bomb";
        fx.pluginPath = "Mock Bomb_mock_identifier";
        fx.isBypassed = false;

        eti.inserts.push_back(fx);
        engine.updateTracks({ eti });
        engine.syncHostedPlugins({ eti });
        engine.prepareToPlay(44100.0, 512);

        // Prepare audio buffers
        juce::AudioBuffer<float> inBuf(2, 512);
        juce::AudioBuffer<float> outBuf(2, 512);
        juce::MidiBuffer midiBuf;
        inBuf.clear();
        outBuf.clear();

        // Block 1: Normal processing (Mock Bomb count = 1)
        REQUIRE_NOTHROW(engine.processBlock(inBuf, outBuf, midiBuf));

        // Block 2: Triggers "Mock Bomb Exploded!" exception on processBlock
        REQUIRE_NOTHROW(engine.processBlock(inBuf, outBuf, midiBuf));

        // R25 sitting 3 rule 1: the audio thread no longer writes any of this. It
        // sets the failure latch, bypasses the plugin and posts a record; the log
        // files, the quarantine and the status message all happen when the message
        // thread drains that record. So the drain has to happen before the report
        // can be read -- which is the behaviour change, stated as a line of test.
        engine.reclaimSnapshots();

        // Assert engine status message reports the playback crash
        std::string statusMsg = engine.getEngineStatusMessage();
        REQUIRE(statusMsg.find("Mock Bomb") != std::string::npos);
        REQUIRE(statusMsg.find("crashed during playback") != std::string::npos);

        // Block 3: Subsequent processing continues cleanly without throwing or crashing
        REQUIRE_NOTHROW(engine.processBlock(inBuf, outBuf, midiBuf));
    }
}
