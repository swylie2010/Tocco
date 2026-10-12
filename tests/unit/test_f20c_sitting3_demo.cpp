#include <catch2/catch_test_macros.hpp>
#include <state/StateModels.h>
#include <engine/AudioEngine.h>
#include <state/CommandVocabulary.h>
#include <juce_core/juce_core.h>
#include <memory>
#include <string>
#include <vector>

#include "TestFixtures.h"

using namespace MusiqueBox;

TEST_CASE("F20c Sitting 3 - Demo Song and Template Integrity Proof Rule 25", "[f20c]") {
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;

    juce::File templatesDir = juce::File::getCurrentWorkingDirectory().getChildFile("assets").getChildFile("templates");
    if (!templatesDir.isDirectory()) {
        templatesDir = juce::File::getSpecialLocation(juce::File::currentExecutableFile)
                           .getParentDirectory().getChildFile("assets").getChildFile("templates");
    }

    REQUIRE(templatesDir.isDirectory());

    // 1. Verify Demo Song exists
    juce::File demoSongFile = templatesDir.getChildFile("Demo Song.json");
    REQUIRE(demoSongFile.existsAsFile());

    // 2. Load Demo Song and assert valid contents
    ProjectState demoProject;
    LoadProjectCommand demoCmd(demoSongFile.getFullPathName().toStdString(), &engine);
    REQUIRE(demoCmd.execute(demoProject));
    REQUIRE(demoProject.tracks.size() >= 3);
    REQUIRE(demoProject.bpm == 116.0);

    // 3. Test missing template fails cleanly without falling back to blank
    juce::File missingFile = templatesDir.getChildFile("NonExistentTemplate.json");
    ProjectState missingProject;
    LoadProjectCommand missingCmd(missingFile.getFullPathName().toStdString(), &engine);
    REQUIRE_FALSE(missingCmd.execute(missingProject));
    REQUIRE(missingProject.tracks.empty());
    REQUIRE(missingCmd.getErrorMessage().find("Project file does not exist") != std::string::npos);

    // 4. Test opening all templates in assets/templates/
    juce::Array<juce::File> templateFiles;
    templatesDir.findChildFiles(templateFiles, juce::File::findFiles, false, "*.json");
    REQUIRE(templateFiles.size() >= 4);

    for (const auto& tFile : templateFiles) {
        ProjectState pState;
        LoadProjectCommand cmd(tFile.getFullPathName().toStdString(), &engine);
        REQUIRE(cmd.execute(pState));
        if (tFile.getFileNameWithoutExtension() != "Empty Project") {
            REQUIRE_FALSE(pState.tracks.empty());
        }
    }
}
