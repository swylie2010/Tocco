#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include "engine/StemSeparator.h"
#include "agent/ServiceRegistry.h"
#include "state/CommandVocabulary.h"
#include "state/StateModels.h"

#include <juce_core/juce_core.h>
#include <juce_audio_basics/juce_audio_basics.h>
#include <cmath>

namespace MusiqueBox {

TEST_CASE("Stem Separator Socket Registration and Named Refusal", "[f43_sitting2]") {
    ServiceRegistry::getInstance().clearForTesting();

    juce::File servicesDir = juce::File::getCurrentWorkingDirectory().getChildFile("assets").getChildFile("services");
    if (!servicesDir.exists()) {
        servicesDir = juce::File::getSpecialLocation(juce::File::currentExecutableFile)
                          .getParentDirectory().getChildFile("assets").getChildFile("services");
    }
    ServiceRegistry::getInstance().scanServicesDirectory(servicesDir);

    SECTION("Validated socket registration") {
        std::string refusal = StemSeparator::validateServiceSocket();
        REQUIRE(refusal.empty());
    }

    SECTION("Unregistered socket produces named refusal") {
        ServiceRegistry::getInstance().clearForTesting();
        std::string refusal = StemSeparator::validateServiceSocket();
        REQUIRE_FALSE(refusal.empty());
        REQUIRE(refusal.find("stem_separator") != std::string::npos);

        // SeparateAudioBuffer returns named refusal without crashing
        juce::AudioBuffer<float> dummyBuffer(2, 44100);
        dummyBuffer.clear();
        StemSeparationResult res = StemSeparator::separateAudioBuffer(dummyBuffer, 44100.0);
        REQUIRE_FALSE(res.success);
        REQUIRE(res.refusalReason.find("stem_separator") != std::string::npos);

        // Restore service registry
        ServiceRegistry::getInstance().scanServicesDirectory(servicesDir);
    }
}

TEST_CASE("Stem Separation Signal Correlation on Known Summed Fixture", "[f43_sitting2]") {
    juce::File servicesDir = juce::File::getCurrentWorkingDirectory().getChildFile("assets").getChildFile("services");
    ServiceRegistry::getInstance().scanServicesDirectory(servicesDir);

    int numSamples = 44100; // 1 second @ 44.1 kHz
    double sampleRate = 44100.0;
    juce::AudioBuffer<float> bassSource(1, numSamples);
    juce::AudioBuffer<float> vocalsSource(1, numSamples);
    juce::AudioBuffer<float> compositeInput(1, numSamples);

    bassSource.clear();
    vocalsSource.clear();
    compositeInput.clear();

    float* bPtr = bassSource.getWritePointer(0);
    float* vPtr = vocalsSource.getWritePointer(0);
    float* cPtr = compositeInput.getWritePointer(0);

    for (int i = 0; i < numSamples; ++i) {
        float t = static_cast<float>(i) / static_cast<float>(sampleRate);
        // Bass: 80 Hz sine wave
        bPtr[i] = 0.5f * std::sin(2.0f * 3.14159265f * 80.0f * t);
        // Vocals: 1200 Hz sine wave
        vPtr[i] = 0.5f * std::sin(2.0f * 3.14159265f * 1200.0f * t);
        // Composite = Bass + Vocals
        cPtr[i] = bPtr[i] + vPtr[i];
    }

    StemSeparationResult result = StemSeparator::separateAudioBuffer(compositeInput, sampleRate);
    REQUIRE(result.success);
    REQUIRE(result.confidence >= 0.3f);
    REQUIRE(result.stems.find("bass") != result.stems.end());
    REQUIRE(result.stems.find("vocals") != result.stems.end());

    float bassSelfCorr = StemSeparator::calculateBufferCorrelation(result.stems["bass"], bassSource);
    float bassCrossCorr = StemSeparator::calculateBufferCorrelation(result.stems["bass"], vocalsSource);

    float vocalSelfCorr = StemSeparator::calculateBufferCorrelation(result.stems["vocals"], vocalsSource);
    float vocalCrossCorr = StemSeparator::calculateBufferCorrelation(result.stems["vocals"], bassSource);

    // Rule 25 Assertion: output correlates with source stem above threshold and below cross-correlation threshold
    REQUIRE(bassSelfCorr > 0.60f);
    REQUIRE(bassCrossCorr < 0.40f);
    REQUIRE(vocalSelfCorr > 0.50f);
    REQUIRE(vocalCrossCorr < 0.40f);
}

TEST_CASE("SeparateStemsCommand Execution, Refusal & Undo", "[f43_sitting2]") {
    juce::File servicesDir = juce::File::getCurrentWorkingDirectory().getChildFile("assets").getChildFile("services");
    ServiceRegistry::getInstance().scanServicesDirectory(servicesDir);

    ProjectState project;
    project.sandboxProjectRoot = "temp_test_stems_project";
    juce::File audioDir("temp_test_stems_project/audio");
    audioDir.createDirectory();

    juce::File testAudioFile = audioDir.getChildFile("test_input.wav");
    juce::WavAudioFormat wavFormat;
    {
        std::unique_ptr<juce::OutputStream> outStream(testAudioFile.createOutputStream());
        REQUIRE(outStream != nullptr);
        std::unique_ptr<juce::AudioFormatWriter> writer(wavFormat.createWriterFor(outStream.release(), 44100.0, 1, 16, {}, 0));
        REQUIRE(writer != nullptr);
        juce::AudioBuffer<float> buf(1, 22050);
        buf.clear();
        for (int i = 0; i < 22050; ++i) {
            buf.setSample(0, i, 0.4f * std::sin(2.0f * 3.14159265f * 220.0f * i / 44100.0f));
        }
        writer->writeFromAudioSampleBuffer(buf, 0, 22050);
    }

    project.referenceTrackPath = testAudioFile.getFullPathName().toStdString();
    project.referenceTrackActive = true;

    SeparateStemsCommand cmd("", testAudioFile.getFullPathName().toStdString());
    bool ok = cmd.execute(project);
    REQUIRE(ok);
    REQUIRE(project.tracks.size() == 4);
    REQUIRE(cmd.getCreatedTrackIds().size() == 4);

    // Verify atomic Undo restores tracks vector
    bool undoOk = cmd.undo(project);
    REQUIRE(undoOk);
    REQUIRE(project.tracks.empty());

    // Clean up temporary test files
    testAudioFile.deleteFile();
    juce::File("temp_test_stems_project").deleteRecursively();
}

} // namespace MusiqueBox
