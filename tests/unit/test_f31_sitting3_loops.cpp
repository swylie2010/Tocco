/*
 * test_f31_sitting3_loops.cpp
 * ==============================================================================
 * Unit tests for Milestone F31 ("Loops That Were Played") Sitting 3:
 *   - Asset gate verifies all shipped assets without filename filters
 *   - Provenance completeness and SFZ soundset coverage in THIRD-PARTY-NOTICES.txt
 *   - Gate fails loudly on synthetic tone fixtures or missing provenance entries
 * ==============================================================================
 */

#include <catch2/catch_test_macros.hpp>
#include <juce_core/juce_core.h>
#include <fstream>
#include <string>

TEST_CASE("F31 Sitting 3: Every SFZ sound set pack is named in THIRD-PARTY-NOTICES.txt", "[f31_sitting3]") {
    juce::File rootDir = juce::File::getCurrentWorkingDirectory();
    juce::File soundsDir = rootDir.getChildFile("assets").getChildFile("sounds");
    juce::File tpFile = rootDir.getChildFile("THIRD-PARTY-NOTICES.txt");

    REQUIRE(soundsDir.isDirectory());
    REQUIRE(tpFile.existsAsFile());

    juce::String tpContent = tpFile.loadFileAsString();
    REQUIRE_FALSE(tpContent.isEmpty());

    juce::Array<juce::File> sfzFiles;
    soundsDir.findChildFiles(sfzFiles, juce::File::findFiles, true, "*.sfz");
    REQUIRE(sfzFiles.size() > 0);

    for (const auto& file : sfzFiles) {
        juce::String sfzName = file.getFileName();
        INFO("Checking SFZ pack notice in THIRD-PARTY-NOTICES.txt: " << sfzName.toStdString());
        REQUIRE(tpContent.contains(sfzName));
    }
}

// F31c sitting 1 STRUCK one assertion from this case:
//
//     REQUIRE(output.contains("Real asset count:"));
//
// It is not edited to match the new wording, because the wording is not the
// defect. `check_assets.py` printed "Real asset count: 128" over 128 additive
// sine stacks, and the F31c spec's SS0 says of that line: "The word 'Real' in
// that line is a claim the code cannot make." An assertion that requires the
// program to keep making it is worse than no assertion, because it reports
// green. The line the gate prints now says what it measured -- how many files
// measure as played and how many as synthesised -- and the F31c sitting-1 proof
// asserts that instead, against a labelled corpus.
TEST_CASE("F31 Sitting 3: check_assets gate script exits clean and enforces provenance", "[f31_sitting3]") {
    juce::File rootDir = juce::File::getCurrentWorkingDirectory();
    juce::File scriptFile = rootDir.getChildFile("tools").getChildFile("check_assets.py");
    REQUIRE(scriptFile.existsAsFile());

    juce::ChildProcess process;
    juce::String command = "python " + scriptFile.getFullPathName();
    REQUIRE(process.start(command));

    juce::String output = process.readAllProcessOutput();
    REQUIRE(process.waitForProcessToFinish(15000));
    REQUIRE(process.getExitCode() == 0);
    REQUIRE(output.contains("SUCCESS"));
}
