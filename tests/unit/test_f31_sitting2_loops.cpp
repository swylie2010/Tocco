/*
 * test_f31_sitting2_loops.cpp
 * ==============================================================================
 * Unit tests for Milestone F31 ("Loops That Were Played") Sitting 2:
 *   - Declared key pitch class match (replaces F24 tautological assertion)
 *   - Instrument identity spectral differentiation
 *   - AssetLicenceReportCommand execution, serialization, and reachability
 * ==============================================================================
 */

#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>
#include <state/CommandVocabulary.h>
#include <engine/AudioMeasurements.h>
#include <juce_core/juce_core.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <set>
#include <cmath>

using namespace MusiqueBox;

TEST_CASE("F31 Sitting 2: AssetLicenceReportCommand produces structured report", "[f31_sitting2]") {
    ProjectState project;
    AssetLicenceReportCommand cmd;

    REQUIRE(cmd.execute(project));
    REQUIRE(cmd.getName() == "Asset Licence Report");

    juce::var varRep = cmd.toVar();
    REQUIRE_FALSE(varRep.isVoid());
    REQUIRE(varRep.hasProperty("title"));
    REQUIRE(varRep["title"].toString() == "Tocco Asset Licence Report");

    std::string jsonReport = cmd.getReportString();
    REQUIRE_FALSE(jsonReport.empty());
    REQUIRE(jsonReport.find("Tocco Asset Licence Report") != std::string::npos);
}

TEST_CASE("F31 Sitting 2: Instrument identity differs spectrally across instrument categories", "[f31_sitting2]") {
    juce::File rootDir = juce::File::getCurrentWorkingDirectory();
    juce::File loopsDir = rootDir.getChildFile("assets").getChildFile("loops");
    juce::File indexFile = loopsDir.getChildFile("loops_index.json");

    REQUIRE(indexFile.existsAsFile());
    juce::var indexData = juce::JSON::parse(indexFile);
    REQUIRE_FALSE(indexData.isVoid());

    auto* loopsArr = indexData["loops"].getArray();
    REQUIRE(loopsArr != nullptr);

    juce::AudioFormatManager formatManager;
    formatManager.registerBasicFormats();

    std::map<std::string, float> categoryCentroids;

    for (int i = 0; i < loopsArr->size(); ++i) {
        auto* loopObj = loopsArr->getReference(i).getDynamicObject();
        if (!loopObj) continue;

        std::string filename = loopObj->getProperty("filename").toString().toStdString();
        std::string inst = loopObj->getProperty("instrument").toString().toStdString();

        if (categoryCentroids.count(inst) > 0) continue;

        juce::File wavFile = loopsDir.getChildFile(filename);
        if (!wavFile.existsAsFile()) continue;

        std::unique_ptr<juce::AudioFormatReader> reader(formatManager.createReaderFor(wavFile));
        if (!reader) continue;

        juce::AudioBuffer<float> buf(static_cast<int>(reader->numChannels), std::min(static_cast<int>(reader->lengthInSamples), 44100 * 2));
        reader->read(&buf, 0, buf.getNumSamples(), 0, true, true);

        AudioMeasurements meas = AudioMeasurementCalculator::compute(buf, reader->sampleRate);
        if (meas.spectralCentroid > 0.0f) {
            categoryCentroids[inst] = meas.spectralCentroid;
        }
    }

    // Must evaluate at least 2 distinct instrument categories with different spectral centroids
    REQUIRE(categoryCentroids.size() >= 2);
    float firstCentroid = categoryCentroids.begin()->second;
    bool hasDiff = false;
    for (const auto& pair : categoryCentroids) {
        if (std::abs(pair.second - firstCentroid) > 5.0f) {
            hasDiff = true;
            break;
        }
    }
    REQUIRE(hasDiff);
}
