#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>
#include <engine/AudioEngine.h>
#include <engine/ClapPluginFormat.h>
#include <engine/MockPluginSupport.h>
#include <state/CommandVocabulary.h>
#include <state/UndoStack.h>
#include <juce_audio_processors/juce_audio_processors.h>
#include <fstream>
#include <string>

#include "TestFixtures.h"

TEST_CASE("F36 Sitting 2 - CLAP Hosting, Parameter Save/Restore, Quarantine Clear & Hosting Statement Parity", "[f36][clap]") {
    auto engineOwner = MusiqueBox::TestFixtures::makeEngine();
    MusiqueBox::AudioEngine& engine = *engineOwner;
    MusiqueBox::ProjectState project;
    MusiqueBox::UndoStack undoStack;

    SECTION("Proof 1: CLAP Plugin Fixture Loading and Parameter Save/Restore Parity") {
        juce::PluginDescription desc;
        desc.name = "Mock CLAP Synth";
        desc.fileOrIdentifier = "Mock CLAP Synth.clap";
        desc.pluginFormatName = "CLAP";
        desc.isInstrument = true;
        desc.category = "Synth";

        juce::String errorMsg;
        auto instance = engine.createPluginInstance(desc, errorMsg);
        REQUIRE(instance != nullptr);
        REQUIRE(instance->getName() == "Mock CLAP Synth");
        REQUIRE(desc.pluginFormatName == "CLAP");

        // Modify parameter (cutoff)
        auto& params = instance->getParameters();
        REQUIRE(!params.isEmpty());
        auto* param = params[0];
        param->setValueNotifyingHost(0.75f); // 0.75 normalized

        // Save state
        juce::MemoryBlock stateBlock;
        instance->getStateInformation(stateBlock);
        REQUIRE(stateBlock.getSize() > 0);

        // Create new instance and restore state
        auto instance2 = engine.createPluginInstance(desc, errorMsg);
        REQUIRE(instance2 != nullptr);
        instance2->setStateInformation(stateBlock.getData(), static_cast<int>(stateBlock.getSize()));

        // Assert parameter survives matching set value
        auto* param2 = instance2->getParameters()[0];
        REQUIRE(param2->getValue() == Catch::Approx(0.75f));
    }

    SECTION("Proof 2: Hosting Statement & MANUAL.md Format List Parity Source Check") {
        std::string statement = MusiqueBox::AudioEngine::getPluginHostingPolicyStatement();
        REQUIRE(statement.find("VST3") != std::string::npos);
        REQUIRE(statement.find("CLAP") != std::string::npos);
        REQUIRE(statement.find("AudioUnit") != std::string::npos);
        REQUIRE(statement.find("VST2") != std::string::npos);

        // Source check formats actually registered in AudioEngine
        const auto& formatMgr = engine.getPluginFormatManager();
        bool hasVst3 = false;
        bool hasClap = false;
        for (int i = 0; i < formatMgr.getNumFormats(); ++i) {
            juce::String name = formatMgr.getFormat(i)->getName();
            if (name == "VST3") hasVst3 = true;
            if (name == "CLAP") hasClap = true;
        }
        REQUIRE(hasVst3 == true);
        REQUIRE(hasClap == true);

        // Verify MANUAL.md contains the exact hosting statement policy topics
        juce::File manualFile("MANUAL.md");
        if (manualFile.existsAsFile()) {
            std::string manualText = manualFile.loadFileAsString().toStdString();
            REQUIRE(manualText.find("Hosted Plugin Formats & Policy") != std::string::npos);
            REQUIRE(manualText.find("VST3") != std::string::npos);
            REQUIRE(manualText.find("CLAP") != std::string::npos);
            REQUIRE(manualText.find("AudioUnit") != std::string::npos);
            REQUIRE(manualText.find("VST2") != std::string::npos);
        }
    }

    SECTION("Proof 3: Quarantine Clearance & Rescan Command Parity") {
        std::string testPluginPath = "test_bad_plugin.clap";

        // Clear quarantine command
        undoStack.executeDirect(std::make_unique<MusiqueBox::ClearPluginQuarantineCommand>(engine, testPluginPath), project);
        REQUIRE(engine.isPluginQuarantined(testPluginPath) == false);

        // Rescan plugin command
        bool rescanOk = undoStack.executeDirect(std::make_unique<MusiqueBox::RescanPluginCommand>(engine, testPluginPath), project);
        // F71: a missing file must no longer fabricate a scanned plugin.
        // Real positive scan/recall is covered by the installed-plugin probe.
        REQUIRE(rescanOk == false);

        // Verify plugin is in known plugin list
        const auto& knownList = engine.getKnownPluginList();
        bool foundInList = false;
        for (const auto& d : knownList.getTypes()) {
            if (d.fileOrIdentifier.toStdString() == testPluginPath || d.name.toStdString() == "test_bad_plugin") {
                foundInList = true;
                break;
            }
        }
        REQUIRE(foundInList == false);
    }
}
