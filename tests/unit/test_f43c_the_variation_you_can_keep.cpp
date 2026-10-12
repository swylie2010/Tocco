/**
 * F43c proof: measurements come from fixtures, analysis claims match audio,
 * a variation can be auditioned without changing the project, and corpus
 * decisions come from data rather than a hardcoded ladder.
 */
#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>
#include <agent/ServiceRegistry.h>
#include <agent/McpServer.h>
#include <engine/SongAnalyzer.h>
#include <engine/StemSeparator.h>
#include <state/CommandVocabulary.h>
#include <shadow/ShadowState.h>
#include <ui/MainComponent.h>
#include "TestFixtures.h"

#include <cmath>

using namespace MusiqueBox;

namespace {

juce::AudioBuffer<float> acceleratingClicks(double sampleRate, double seconds) {
    juce::AudioBuffer<float> audio(1, static_cast<int>(sampleRate * seconds));
    audio.clear();
    for (double time = 0.0; time < seconds;) {
        const int sample = static_cast<int>(time * sampleRate);
        for (int i = 0; i < 40 && sample + i < audio.getNumSamples(); ++i)
            audio.setSample(0, sample + i, 1.0f - i / 40.0f);
        const double bpm = 100.0 + 40.0 * (time / seconds);
        time += 60.0 / bpm;
    }
    return audio;
}

juce::AudioBuffer<float> timbreChange(double sampleRate, double seconds) {
    juce::AudioBuffer<float> audio(1, static_cast<int>(sampleRate * seconds));
    for (int i = 0; i < audio.getNumSamples(); ++i) {
        const double t = i / sampleRate;
        float value = 0.4f * std::sin(2.0 * juce::MathConstants<double>::pi * 261.63 * t);
        if (t >= seconds / 2.0)
            value += 0.3f * std::sin(2.0 * juce::MathConstants<double>::pi * 329.63 * t)
                   + 0.3f * std::sin(2.0 * juce::MathConstants<double>::pi * 392.00 * t);
        audio.setSample(0, i, value);
    }
    return audio;
}

juce::AudioBuffer<float> cMajorTriad(double sampleRate, double seconds) {
    juce::AudioBuffer<float> audio(1, static_cast<int>(sampleRate * seconds));
    for (int i = 0; i < audio.getNumSamples(); ++i) {
        const double t = i / sampleRate;
        audio.setSample(0, i,
            0.3f * std::sin(2.0 * juce::MathConstants<double>::pi * 261.63 * t)
          + 0.3f * std::sin(2.0 * juce::MathConstants<double>::pi * 329.63 * t)
          + 0.3f * std::sin(2.0 * juce::MathConstants<double>::pi * 392.00 * t));
    }
    return audio;
}

SongAnalysisData analysisAt(double bpm) {
    SongAnalysisData analysis;
    analysis.hasAnalysis = true;
    analysis.detectedBpm = bpm;
    analysis.detectedKeyRoot = "C";
    analysis.detectedKeyMode = "major";
    analysis.sourceFilePath = "fixture.wav";
    return analysis;
}

} // namespace

TEST_CASE("F43c tempo tracking maps an accelerating fixture", "[f43c][sitting2]") {
    const auto result = SongAnalyzer::analyzeAudioBuffer(acceleratingClicks(8000.0, 24.0), 8000.0);
    REQUIRE(result.hasAnalysis);
    REQUIRE(result.detectedTempoEvents.size() >= 2);
    REQUIRE(result.detectedTempoEvents.front().bpm < result.detectedTempoEvents.back().bpm);
    REQUIRE(result.detectedTempoEvents.front().bpm == Catch::Approx(100.0).margin(12.0));
    REQUIRE(result.detectedTempoEvents.back().bpm == Catch::Approx(140.0).margin(15.0));
}

TEST_CASE("F43c novelty segmentation finds a known timbral boundary", "[f43c][sitting2]") {
    const auto result = SongAnalyzer::analyzeAudioBuffer(timbreChange(8000.0, 12.0), 8000.0);
    REQUIRE(result.hasAnalysis);
    REQUIRE(result.sectionMethod.find("novelty") != std::string::npos);
    REQUIRE(result.sectionMarkers.size() >= 2);
    REQUIRE(result.sectionMarkers[1].timeSec == Catch::Approx(6.0).margin(1.1));
}

TEST_CASE("F43c chord ear covers a fourth-octave triad", "[f43c][sitting2]") {
    const auto result = SongAnalyzer::analyzeAudioBuffer(cMajorTriad(8000.0, 6.0), 8000.0);
    REQUIRE(result.hasAnalysis);
    REQUIRE_FALSE(result.detectedChords.empty());
    REQUIRE(result.detectedChords.front().chord == "C");
    REQUIRE(result.detectedChords.front().confidenceMeasured);
}

TEST_CASE("F43c corpus changes both tempo and drummer", "[f43c][sitting3]") {
    ProjectState slowProject, fastProject;
    ProposeArrangementCommand slow(analysisAt(128.0), 0.05, "tests/fixtures/f43c/genres_95.json");
    ProposeArrangementCommand fast(analysisAt(128.0), 0.05, "tests/fixtures/f43c/genres_145.json");
    REQUIRE(slow.execute(slowProject));
    REQUIRE(fast.execute(fastProject));
    REQUIRE(slow.getResult().proposedBpm == Catch::Approx(95.0));
    REQUIRE(fast.getResult().proposedBpm == Catch::Approx(145.0));
    REQUIRE(slow.getResult().proposedDrummerCharacter == "jack_rock");
    REQUIRE(fast.getResult().proposedDrummerCharacter == "synthia_electronic");
}

TEST_CASE("F43c corpus refuses an unknown drummer by name", "[f43c][sitting3][negative]") {
    ProjectState project;
    ProposeArrangementCommand command(analysisAt(128.0), 0.05,
        "tests/fixtures/f43c/genres_unknown_drummer.json");
    REQUIRE_FALSE(command.execute(project));
    REQUIRE(command.getErrorMessage().find("invented_drummer") != std::string::npos);
}

TEST_CASE("F43c band confidence belongs to each result band", "[f43c][sitting3]") {
    ServiceRegistry::getInstance().clearForTesting();
    ServiceRegistry::getInstance().scanServicesDirectory(
        juce::File::getCurrentWorkingDirectory().getChildFile("assets/services"));
    auto input = timbreChange(8000.0, 2.0);
    const auto result = StemSeparator::separateAudioBuffer(input, 8000.0);
    REQUIRE(result.success);
    REQUIRE(result.perStemConfidence.size() == result.stems.size());
    for (const auto& item : result.perStemConfidence) {
        REQUIRE(item.second >= 0.0f);
        REQUIRE(item.second <= 1.0f);
    }
}

TEST_CASE("F43c variation cancellation is named", "[f43c][sitting1][negative]") {
    ProjectState project;
    project.serviceBudget = 10;
    GenerateVariationCommand command("whole_arrangement", 0.50, "", false, [] { return true; });
    REQUIRE_FALSE(command.execute(project));
    REQUIRE(command.getResult().refusalReason.find("cancelled") != std::string::npos);
}

TEST_CASE("F43c analysis and band splitting honour cancellation", "[f43c][sitting2][negative]") {
    auto audio = acceleratingClicks(8000.0, 24.0);
    int analysisChecks = 0;
    const auto analysis = SongAnalyzer::analyzeAudioBuffer(
        audio, 8000.0, nullptr, {}, [&analysisChecks] { return ++analysisChecks >= 2; });
    REQUIRE(analysisChecks >= 2);
    REQUIRE_FALSE(analysis.hasAnalysis);

    juce::File servicesDir = juce::File::getCurrentWorkingDirectory()
        .getChildFile("assets").getChildFile("services");
    ServiceRegistry::getInstance().scanServicesDirectory(servicesDir);
    const auto split = StemSeparator::separateAudioBuffer(audio, 8000.0, [] { return true; });
    REQUIRE_FALSE(split.success);
    REQUIRE(split.refusalReason.find("cancelled") != std::string::npos);
}

TEST_CASE("F43c MCP names the built-in split honestly", "[f43c][sitting3]") {
    ProjectState project;
    auto engine = TestFixtures::makeEngine();
    UndoStack stack;
    ShadowStateBuffer shadow;
    McpServer server(project, *engine, stack, shadow, true);
    REQUIRE(server.getToolDescription("separate_stems") ==
            "Separate audio offline into vocals, drums, bass, and other with the registered local model. If its verified runtime is unavailable, return explicitly labelled frequency bands instead.");
}

TEST_CASE("F43c A B switch changes the engine and reject preserves the project", "[f43c][sitting1][gui]") {
    ProjectState project;
    project.bpm = 100.0;
    project.serviceBudget = 10;
    GenerateVariationCommand generate("feel_shift", 0.50, "", false);
    REQUIRE(generate.execute(project));
    const auto before = serializeProject(project, 0.0, false);

    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    UndoStack undo(20);
    auto mainOwner = TestFixtures::makeMainComponent(project, engine, undo);
    MainComponent& main = *mainOwner;
    main.getDeviceManager().removeAudioCallback(&main);

    REQUIRE(main.setVariationAuditionSource(true));
    REQUIRE(engine.getBpm() == Catch::Approx(105.0));
    REQUIRE(main.setVariationAuditionSource(false));
    REQUIRE(engine.getBpm() == Catch::Approx(100.0));
    main.discardVariation();
    REQUIRE_FALSE(LastVariation::exists());
    REQUIRE(serializeProject(project, 0.0, false) == before);
}
