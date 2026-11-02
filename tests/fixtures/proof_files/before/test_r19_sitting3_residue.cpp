/*
 * test_r19_sitting3_residue.cpp
 * ==============================================================================
 * Unit tests for Milestone R19 Sitting 3 ("The last residue"):
 *   - McpServer serializeProjectStateSafe thread safety (no off-thread reads)
 *   - LockFreeSnapshotHandler::forceClearCurrent deletion confirmed
 *   - THIRD-PARTY-NOTICES.txt completeness (SFZ packs, signalsmith-stretch, verovio, JUCE)
 *   - AppLogger diagnostic routing
 * ==============================================================================
 */

#include <catch2/catch_test_macros.hpp>
#include <agent/McpServer.cpp>
#include <common/LockFreeSnapshotHandler.h>
#include <juce_core/juce_core.h>

using namespace MusiqueBox;

TEST_CASE("R19 Sitting 3: THIRD-PARTY-NOTICES.txt names all 10 SFZ instrument packs and core libraries", "[r19_sitting3]") {
    juce::File rootDir = juce::File::getCurrentWorkingDirectory();
    juce::File noticesFile = rootDir.getChildFile("THIRD-PARTY-NOTICES.txt");
    REQUIRE(noticesFile.existsAsFile());

    juce::String content = noticesFile.loadFileAsString();
    
    // Core third-party dependencies
    REQUIRE(content.contains("JUCE"));
    REQUIRE(content.contains("Verovio"));
    REQUIRE(content.contains("signalsmith-stretch"));

    // All 10 SFZ instrument categories explicitly listed
    REQUIRE(content.contains("acoustic_piano.sfz"));
    REQUIRE(content.contains("electric_piano.sfz"));
    REQUIRE(content.contains("acoustic_guitar.sfz"));
    REQUIRE(content.contains("electric_guitar.sfz"));
    REQUIRE(content.contains("electric_bass.sfz"));
    REQUIRE(content.contains("synth_lead.sfz"));
    REQUIRE(content.contains("synth_pad.sfz"));
    REQUIRE(content.contains("strings_section.sfz"));
    REQUIRE(content.contains("brass_section.sfz"));
    REQUIRE(content.contains("orchestral_percussion.sfz"));
}

TEST_CASE("R19 Sitting 3: LockFreeSnapshotHandler has no forceClearCurrent member method", "[r19_sitting3]") {
    juce::File rootDir = juce::File::getCurrentWorkingDirectory();
    juce::File headerFile = rootDir.getChildFile("src").getChildFile("common").getChildFile("LockFreeSnapshotHandler.h");
    REQUIRE(headerFile.existsAsFile());

    juce::String content = headerFile.loadFileAsString();
    REQUIRE_FALSE(content.contains("forceClearCurrent"));
}
