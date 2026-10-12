/*
 * test_r18_sitting1_templates.cpp
 * ==============================================================================
 * Unit tests for Milestone R18 Sitting 1: "A template is not a project"
 * ==============================================================================
 */

#include <catch2/catch_test_macros.hpp>
#include <state/CommandVocabulary.h>
#include <state/StateModels.h>
#include <juce_core/juce_core.h>

using namespace MusiqueBox;

TEST_CASE("R18 Sitting 1: Load each shipped template and verify projectFilePath is empty", "[r18_sitting1]") {
    juce::File exeFile = juce::File::getSpecialLocation(juce::File::currentExecutableFile);
    juce::File templatesDir = exeFile.getParentDirectory().getChildFile("assets").getChildFile("templates");
    if (!templatesDir.exists()) {
        templatesDir = juce::File::getCurrentWorkingDirectory().getChildFile("assets").getChildFile("templates");
    }
    
    REQUIRE(templatesDir.exists());
    
    std::vector<std::string> templateNames = {
        "Beat Maker.json",
        "Demo Song.json",
        "Empty Project.json",
        "Songwriter.json",
        "Vocal Take.json"
    };

    for (const auto& name : templateNames) {
        juce::File tFile = templatesDir.getChildFile(name);
        REQUIRE(tFile.existsAsFile());
        
        ProjectState project;
        LoadProjectCommand cmd(tFile.getFullPathName().toStdString(), nullptr, true /* isTemplate */);
        REQUIRE(cmd.execute(project));
        
        // Assert projectFilePath is empty per requirement ("a template is read-only source material")
        REQUIRE(project.projectFilePath.empty());
    }
}

TEST_CASE("R18 Sitting 1: SaveProjectCommand with empty path fails", "[r18_sitting1]") {
    ProjectState project;
    REQUIRE(project.projectFilePath.empty());

    SaveProjectCommand cmd(project.projectFilePath, nullptr);
    REQUIRE_FALSE(cmd.execute(project));
    REQUIRE_FALSE(cmd.getErrorMessage().empty());
}

TEST_CASE("R18 Sitting 1: Template directory cleanliness check", "[r18_sitting1]") {
    juce::File exeFile = juce::File::getSpecialLocation(juce::File::currentExecutableFile);
    juce::File templatesDir = exeFile.getParentDirectory().getChildFile("assets").getChildFile("templates");
    if (!templatesDir.exists()) {
        templatesDir = juce::File::getCurrentWorkingDirectory().getChildFile("assets").getChildFile("templates");
    }
    
    REQUIRE(templatesDir.exists());
    REQUIRE_FALSE(templatesDir.getChildFile("recorded_audio").exists());
    REQUIRE_FALSE(templatesDir.getChildFile(".live").exists());
    REQUIRE_FALSE(templatesDir.getChildFile("Beat Maker.json.tocco.autosave").exists());

    juce::Array<juce::File> files;
    templatesDir.findChildFiles(files, juce::File::findFilesAndDirectories, false);
    for (const auto& f : files) {
        REQUIRE(f.getFileExtension().toLowerCase() == ".json");
    }
}
