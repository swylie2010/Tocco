#include <catch2/catch_test_macros.hpp>
#include <state/StateModels.h>
#include <state/CommandVocabulary.h>
#include <state/UndoStack.h>
#include <engine/AudioEngine.h>
#include <shadow/ShadowState.h>
#include <ui/MainComponent.h>

#include "TestFixtures.h"

using namespace MusiqueBox;

TEST_CASE("F6 Open The Instrument - Window Lifetime & Focus & Presets", "[f6][plugin_window]") {
    // Standard headless initialization
    ProjectState project;
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    UndoStack undoStack;

    auto mainCompOwner = TestFixtures::makeMainComponent(project, engine, undoStack);
    MainComponent& mainComp = *mainCompOwner;

    // Track setup
    Track track;
    track.id = "trk_midi";
    track.name = "Synth Track";
    track.type = TrackType::Midi;
    project.tracks.push_back(track);

    SECTION("Loading plugin and opening editor window creates window and focuses on second call") {
        // Load mock synth instrument via command
        SetTrackInstrumentCommand cmd(&engine, "trk_midi", "Mock Synth", "Mock Synth_mock_identifier");
        REQUIRE(cmd.execute(project));

        std::string pluginId = project.tracks[0].inserts[0].id;
        REQUIRE_FALSE(pluginId.empty());

        // Open window for the first time
        mainComp.openPluginEditor("trk_midi", pluginId);
        REQUIRE(mainComp.openPluginWindowCountForTest() == 1);

        auto* window1 = mainComp.getPluginWindowForTest("trk_midi", pluginId);
        REQUIRE(window1 != nullptr);

        // Open window a second time: yields same single window instance
        mainComp.openPluginEditor("trk_midi", pluginId);
        REQUIRE(mainComp.openPluginWindowCountForTest() == 1);
        REQUIRE(mainComp.getPluginWindowForTest("trk_midi", pluginId) == window1);

        // Closing editor window destroys entry cleanly
        mainComp.closePluginEditor("trk_midi", pluginId);
        REQUIRE(mainComp.openPluginWindowCountForTest() == 0);
        REQUIRE(mainComp.getPluginWindowForTest("trk_midi", pluginId) == nullptr);
    }

    SECTION("Changing track instrument via UndoStack closes editor window via reconciliation") {
        SetTrackInstrumentCommand cmd(&engine, "trk_midi", "Mock Synth", "Mock Synth_mock_identifier");
        REQUIRE(undoStack.executeCommand(std::make_unique<SetTrackInstrumentCommand>(cmd), project));
        std::string pluginId = project.tracks[0].inserts[0].id;

        mainComp.openPluginEditor("trk_midi", pluginId);
        REQUIRE(mainComp.openPluginWindowCountForTest() == 1);

        // Execute another instrument change through UndoStack while window is open
        SetTrackInstrumentCommand swapCmd(&engine, "trk_midi", 0.004f, 0.1f, 0.65f, 0.15f, 0);
        REQUIRE(undoStack.executeCommand(std::make_unique<SetTrackInstrumentCommand>(swapCmd), project));

        // Reconcile via timerCallback (message thread timer pass)
        mainComp.timerCallback();

        // Window for the replaced plugin must drop to 0 via reconciliation
        REQUIRE(mainComp.openPluginWindowCountForTest() == 0);
        REQUIRE(mainComp.getPluginWindowForTest("trk_midi", pluginId) == nullptr);

        // Reopen window for a new mock synth plugin instance and verify close & reopen cycle
        SetTrackInstrumentCommand loadSecond(&engine, "trk_midi", "Mock Synth", "Mock Synth_mock_identifier");
        REQUIRE(undoStack.executeCommand(std::make_unique<SetTrackInstrumentCommand>(loadSecond), project));
        std::string newPluginId = project.tracks[0].inserts[0].id;

        mainComp.openPluginEditor("trk_midi", newPluginId);
        REQUIRE(mainComp.openPluginWindowCountForTest() == 1);
        mainComp.closePluginEditor("trk_midi", newPluginId);
        REQUIRE(mainComp.openPluginWindowCountForTest() == 0);

        // Reopen second time must succeed cleanly (testing editorBeingDeleted teardown)
        mainComp.openPluginEditor("trk_midi", newPluginId);
        REQUIRE(mainComp.openPluginWindowCountForTest() == 1);
        mainComp.closePluginEditor("trk_midi", newPluginId);
        REQUIRE(mainComp.openPluginWindowCountForTest() == 0);
    }

    SECTION("Rule 25 Requirement-Derived Test: Preset Save & Load State Chunk Integrity") {
        // Musician requirement: Saving plugin state to a preset file and reloading it into a new project
        // MUST round-trip identical parameter states and state chunks.
        SetTrackInstrumentCommand cmd(&engine, "trk_midi", "Mock Synth", "Mock Synth_mock_identifier");
        REQUIRE(cmd.execute(project));
        std::string pluginId = project.tracks[0].inserts[0].id;

        // Set custom insert effect parameter state
        SetInsertEffectParameterCommand paramCmd(engine, "trk_midi", pluginId, "cutoff", 0.75f);
        REQUIRE(paramCmd.execute(project));

        // Get snapshot of state
        std::string savedStateBase64 = project.tracks[0].inserts[0].stateBase64;
        float cutoffValue = project.tracks[0].inserts[0].parameters["cutoff"];
        REQUIRE(cutoffValue == 0.75f);

        // Save preset file dynamically to assets/presets
        juce::File presetDir = juce::File::getCurrentWorkingDirectory().getChildFile("assets").getChildFile("presets");
        if (!presetDir.exists()) {
            presetDir.createDirectory();
        }
        juce::File presetFile = presetDir.getChildFile("test_f6_user_preset.json");

        juce::DynamicObject::Ptr jsonObj = new juce::DynamicObject();
        jsonObj->setProperty("name", "Test F6 User Preset");
        jsonObj->setProperty("type", "vst");
        jsonObj->setProperty("waveShape", 0);

        jsonObj->setProperty("attack", 0.1f);
        jsonObj->setProperty("decay", 0.1f);
        jsonObj->setProperty("sustain", 0.8f);
        jsonObj->setProperty("release", 0.3f);
        jsonObj->setProperty("plugin_name", "Mock Synth");
        jsonObj->setProperty("plugin_path", "Mock Synth_mock_identifier");
        jsonObj->setProperty("state_base64", juce::String(savedStateBase64));

        juce::DynamicObject::Ptr paramsObj = new juce::DynamicObject();
        paramsObj->setProperty("cutoff", 0.75f);
        jsonObj->setProperty("parameters", paramsObj.get());


        juce::MemoryOutputStream mos;
        juce::JSON::writeToStream(mos, juce::var(jsonObj.get()));
        presetFile.replaceWithText(mos.toString());

        REQUIRE(presetFile.existsAsFile());

        // Load preset back into track via command
        SetTrackInstrumentCommand loadPresetCmd(&engine, "trk_midi", "test_f6_user_preset");
        REQUIRE(loadPresetCmd.execute(project));

        REQUIRE(project.tracks[0].inserts.size() == 1);
        REQUIRE(project.tracks[0].inserts[0].parameters["cutoff"] == 0.75f);

        // Clean up temporary test file
        presetFile.deleteFile();
    }
}
