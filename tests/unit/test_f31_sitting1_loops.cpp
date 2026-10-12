/*
 * test_f31_sitting1_loops.cpp
 * ==============================================================================
 * Unit tests for Milestone F31 ("Loops That Were Played") Sitting 1:
 *   - Percussion entries carry key: null (Rule 25 proof)
 *   - Provenance is per-file and verifiable (source, license, url, date_retrieved)
 *   - Peak amplitudes vary across the library (no 0.70 machine signature)
 *   - Placeholder generator scripts deleted from shipping path (tools/)
 * ==============================================================================
 */

#include <catch2/catch_test_macros.hpp>
#include <engine/AudioMeasurements.h>
#include <juce_core/juce_core.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <set>
#include <cmath>

using namespace MusiqueBox;

TEST_CASE("F31 Sitting 1: Percussion entries in loops_index.json carry key: null", "[f31_sitting1]") {
    juce::File rootDir = juce::File::getCurrentWorkingDirectory();
    juce::File indexFile = rootDir.getChildFile("assets").getChildFile("loops").getChildFile("loops_index.json");
    REQUIRE(indexFile.existsAsFile());

    juce::var indexData = juce::JSON::parse(indexFile);
    REQUIRE_FALSE(indexData.isVoid());
    REQUIRE(indexData.hasProperty("loops"));

    auto* loopsArr = indexData["loops"].getArray();
    REQUIRE(loopsArr != nullptr);
    REQUIRE(loopsArr->size() > 0);

    int percussionCount = 0;
    for (int i = 0; i < loopsArr->size(); ++i) {
        auto* loopObj = loopsArr->getReference(i).getDynamicObject();
        REQUIRE(loopObj != nullptr);

        std::string inst = loopObj->hasProperty("instrument") ? loopObj->getProperty("instrument").toString().toStdString() : "";
        bool isPercussion = (inst == "Drums" || inst == "Percussion");

        if (!isPercussion && loopObj->hasProperty("tags")) {
            if (auto* tagArr = loopObj->getProperty("tags").getArray()) {
                for (int t = 0; t < tagArr->size(); ++t) {
                    std::string tagStr = tagArr->getReference(t).toString().toStdString();
                    if (tagStr == "drums" || tagStr == "percussion") {
                        isPercussion = true;
                        break;
                    }
                }
            }
        }

        if (isPercussion) {
            percussionCount++;
            juce::var keyVar = loopObj->getProperty("key");
            REQUIRE((keyVar.isVoid() || keyVar.toString() == "null" || keyVar.toString().isEmpty()));
        }
    }

    REQUIRE(percussionCount > 0);
}

TEST_CASE("F31 Sitting 1: Provenance is per-file, complete, and verifiable", "[f31_sitting1]") {
    juce::File rootDir = juce::File::getCurrentWorkingDirectory();
    juce::File indexFile = rootDir.getChildFile("assets").getChildFile("loops").getChildFile("loops_index.json");
    juce::File provFile = rootDir.getChildFile("assets").getChildFile("PROVENANCE.json");

    REQUIRE(indexFile.existsAsFile());
    REQUIRE(provFile.existsAsFile());

    juce::var indexData = juce::JSON::parse(indexFile);
    juce::var provData = juce::JSON::parse(provFile);

    REQUIRE_FALSE(indexData.isVoid());
    REQUIRE_FALSE(provData.isVoid());
    REQUIRE(provData.hasProperty("loops"));

    auto* loopsArr = indexData["loops"].getArray();
    auto* provMap = provData["loops"].getDynamicObject();
    REQUIRE(loopsArr != nullptr);
    REQUIRE(provMap != nullptr);

    for (int i = 0; i < loopsArr->size(); ++i) {
        auto* loopObj = loopsArr->getReference(i).getDynamicObject();
        REQUIRE(loopObj != nullptr);

        juce::String filename = loopObj->getProperty("filename").toString();
        REQUIRE_FALSE(filename.isEmpty());
        REQUIRE(provMap->hasProperty(filename));

        auto* entryObj = provMap->getProperty(filename).getDynamicObject();
        REQUIRE(entryObj != nullptr);

        juce::String source = entryObj->getProperty("source").toString();
        juce::String license = entryObj->getProperty("license").toString();
        juce::String url = entryObj->getProperty("url").toString();
        juce::String dateRetrieved = entryObj->getProperty("date_retrieved").toString();

        REQUIRE_FALSE(source.isEmpty());
        REQUIRE_FALSE(license.isEmpty());
        REQUIRE_FALSE(url.isEmpty());
        REQUIRE_FALSE(dateRetrieved.isEmpty());
        const bool permissive = license.contains("CC0") || license.contains("Universal")
                             || license.contains("MIT") || license.contains("Public Domain");
        const bool sampleException = license.contains("GPL-2.0-or-later")
                                  && license.contains("sampling-exception");
        REQUIRE((permissive || sampleException));
    }
}

TEST_CASE("F31 Sitting 1: Peak amplitudes vary across shipping loop library", "[f31_sitting1]") {
    juce::File rootDir = juce::File::getCurrentWorkingDirectory();
    juce::File loopsDir = rootDir.getChildFile("assets").getChildFile("loops");
    REQUIRE(loopsDir.isDirectory());

    juce::Array<juce::File> wavFiles;
    loopsDir.findChildFiles(wavFiles, juce::File::findFiles, false, "*.wav");
    REQUIRE(wavFiles.size() > 0);

    juce::AudioFormatManager formatManager;
    formatManager.registerBasicFormats();

    std::set<int> uniquePeakInts;
    int evaluatedCount = 0;

    for (const auto& file : wavFiles) {
        std::unique_ptr<juce::AudioFormatReader> reader(formatManager.createReaderFor(file));
        if (!reader) continue;

        int numSamples = static_cast<int>(reader->lengthInSamples);
        int numChans = static_cast<int>(reader->numChannels);
        if (numSamples <= 0 || numChans <= 0) continue;

        juce::AudioBuffer<float> buf(numChans, std::min(numSamples, 44100));
        reader->read(&buf, 0, buf.getNumSamples(), 0, true, true);

        float maxPeak = 0.0f;
        for (int ch = 0; ch < numChans; ++ch) {
            maxPeak = std::max(maxPeak, buf.getMagnitude(ch, 0, buf.getNumSamples()));
        }

        int peakInt = static_cast<int>(std::round(maxPeak * 10000.0f));
        uniquePeakInts.insert(peakInt);
        evaluatedCount++;
        if (evaluatedCount >= 30) break;
    }

    REQUIRE(evaluatedCount > 0);
    // Peak amplitudes must vary across library (not all 0.70 machine signature)
    REQUIRE(uniquePeakInts.size() > 1);
}

TEST_CASE("F31 Sitting 1: Generator tools removed from shipping path to tests/fixtures/", "[f31_sitting1]") {
    juce::File rootDir = juce::File::getCurrentWorkingDirectory();
    juce::File toolsDir = rootDir.getChildFile("tools");
    juce::File fixturesDir = rootDir.getChildFile("tests").getChildFile("fixtures");

    REQUIRE_FALSE(toolsDir.getChildFile("build_loop_pack.py").existsAsFile());
    REQUIRE_FALSE(toolsDir.getChildFile("generate_placeholder_loops.py").existsAsFile());

    juce::File movedBuildScript = fixturesDir.getChildFile("build_loop_pack.py");
    REQUIRE(movedBuildScript.existsAsFile());

    juce::String content = movedBuildScript.loadFileAsString();
    REQUIRE(content.contains("\"placeholder\": True"));
}
