#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <agent/ServiceRegistry.h>
#include <engine/StemSeparator.h>
#include <shadow/ShadowState.h>
#include <state/CommandVocabulary.h>
#include <state/SongCard.h>
#include "TestFixtures.h"
#include <iostream>

using namespace MusiqueBox;
using Catch::Matchers::WithinAbs;

namespace {

juce::File writeMonoFixture(const juce::File& directory, const std::string& name,
                            double seconds = 1.0, double sampleRate = 8000.0) {
    directory.createDirectory();
    const juce::File file = directory.getChildFile(name);
    juce::AudioBuffer<float> audio(1, static_cast<int>(seconds * sampleRate));
    for (int i = 0; i < audio.getNumSamples(); ++i)
        audio.setSample(0, i, 0.2f * std::sin(juce::MathConstants<double>::twoPi * 220.0 * i / sampleRate));
    juce::WavAudioFormat wav;
    auto stream = file.createOutputStream();
    auto writer = std::unique_ptr<juce::AudioFormatWriter>(
        wav.createWriterFor(stream.release(), sampleRate, 1, 16, {}, 0));
    REQUIRE(writer != nullptr);
    REQUIRE(writer->writeFromAudioSampleBuffer(audio, 0, audio.getNumSamples()));
    return file;
}

void registerRealSeparatorManifest() {
    auto& registry = ServiceRegistry::getInstance();
    registry.clearForTesting();
    const juce::File manifest = juce::File::getCurrentWorkingDirectory()
        .getChildFile("assets").getChildFile("services").getChildFile("stem_separator.json");
    REQUIRE(registry.registerServiceFromJson(juce::JSON::parse(manifest), manifest));
}

} // namespace

TEST_CASE("F46 service manifest resolves a real guest and names the heavyweight contract", "[f46]") {
    registerRealSeparatorManifest();
    ServiceDefinition service;
    REQUIRE(ServiceRegistry::getInstance().findService("stem_separator", service));
    REQUIRE(service.executable == "guest/stem_separator.py");
    REQUIRE(service.timeoutMs == 900000);
    REQUIRE(service.license.find("weights are not bundled") != std::string::npos);
    juce::File executable;
    REQUIRE(ServiceRegistry::getInstance().resolveServiceExecutable("stem_separator", executable).empty());
    REQUIRE(executable.existsAsFile());
}

TEST_CASE("F46 missing guest is a named refusal and never falls back", "[f46]") {
    auto& registry = ServiceRegistry::getInstance();
    registry.clearForTesting();
    juce::DynamicObject::Ptr object = new juce::DynamicObject();
    object->setProperty("service", "stem_separator");
    object->setProperty("name", "Missing separator");
    juce::Array<juce::var> capabilities;
    capabilities.add("separate_stems");
    object->setProperty("capabilities", capabilities);
    object->setProperty("executable", "guest/does_not_exist.py");
    object->setProperty("protocol_version", "1.0");
    const juce::File source = juce::File::getCurrentWorkingDirectory()
        .getChildFile("assets").getChildFile("services").getChildFile("missing-test.json");
    REQUIRE(registry.registerServiceFromJson(juce::var(object.get()), source));
    juce::File executable;
    const auto refusal = registry.resolveServiceExecutable("stem_separator", executable);
    REQUIRE(refusal.find("executable is missing") != std::string::npos);
    REQUIRE(refusal.find("does_not_exist.py") != std::string::npos);
}

TEST_CASE("F46 real guest handshakes reports progress and degrades with one honest label", "[f46][guest]") {
    registerRealSeparatorManifest();
    auto temp = juce::File::getSpecialLocation(juce::File::tempDirectory)
        .getNonexistentChildFile("tocco_f46_guest", {}, true);
    REQUIRE(temp.createDirectory());
    const auto input = writeMonoFixture(temp, "mix.wav", 0.1);
    ProjectState project;
    project.sandboxProjectRoot = temp.getFullPathName().toStdString();
    auto result = StemSeparator::separateAudioFileViaService(
        project, input, temp.getChildFile("audio").getChildFile("stems"));
    REQUIRE(result.success);
    REQUIRE(result.observedHandshake);
    REQUIRE(result.observedProgress);
    REQUIRE(result.observedTerminalResult);
    REQUIRE(result.usedBandSplit);
    REQUIRE(result.displayLabel == StemSeparator::resultLabel(true));
    REQUIRE(result.displayLabel == "Frequency-band split (not source separation)");
    REQUIRE_FALSE(result.qualityAvailable);
    REQUIRE(result.fallbackReason.find("MODEL_UNAVAILABLE:") == 0);
    REQUIRE(result.stemFiles.size() == 4);
    temp.deleteRecursively();
}

TEST_CASE("F46 separated-region provenance and real tempo-map length survive serialization", "[f46]") {
    registerRealSeparatorManifest();
    auto temp = juce::File::getSpecialLocation(juce::File::tempDirectory)
        .getNonexistentChildFile("tocco_f46_state", {}, true);
    REQUIRE(temp.createDirectory());
    auto stemsDir = temp.getChildFile("audio").getChildFile("stems").getChildFile("sep_fixture");
    StemSeparationResult completed;
    completed.success = true;
    completed.usedBandSplit = true;
    completed.method = "frequency_band_split";
    completed.displayLabel = StemSeparator::resultLabel(true);
    completed.qualityBasis = "No known-isolated fixture calibration is available for this result";
    for (const auto& name : {"vocals", "drums", "bass", "other"})
        completed.stemFiles[name] = writeMonoFixture(stemsDir, std::string(name) + ".wav", 1.0);

    ProjectState project;
    project.projectFilePath = temp.getChildFile("song.tocco").getFullPathName().toStdString();
    project.sandboxProjectRoot = temp.getFullPathName().toStdString();
    project.bpm = 120.0;
    project.tempoMap.events = {{"tempo_1", 0.0, 60.0, TempoCurveType::Step}};
    SeparateStemsCommand command(completed);
    REQUIRE(command.execute(project));
    REQUIRE(project.tracks.size() == 4);
    const Region& region = project.tracks.front().regions.front();
    REQUIRE_FALSE(juce::File::isAbsolutePath(region.fileReference));
    REQUIRE_THAT(region.lengthBeats, WithinAbs(1.0, 0.01));
    REQUIRE(region.separationLabel == StemSeparator::resultLabel(true));
    REQUIRE_FALSE(region.separationQualityAvailable);

    ProjectState reopened;
    REQUIRE(deserializeProject(serializeProject(project, 0.0, false), reopened));
    REQUIRE(reopened.tracks.front().regions.front().separationLabel == region.separationLabel);
    const auto card = SongCard::createFromProject(reopened, AudioMeasurements{}, "F46 fixture");
    REQUIRE(card.generatedParts.front().separationLabel == region.separationLabel);
    REQUIRE(card.toJsonString().find("separation_quality_available") != std::string::npos);
    temp.deleteRecursively();
}

TEST_CASE("F46 fixture quality rejects returning the unchanged mix", "[f46]") {
    registerRealSeparatorManifest();
    constexpr int samples = 8000;
    juce::AudioBuffer<float> vocal(1, samples), band(1, samples), perfect(1, samples), unchanged(1, samples);
    for (int i = 0; i < samples; ++i) {
        const float v = 0.5f * std::sin(juce::MathConstants<double>::twoPi * 440.0 * i / 8000.0);
        const float b = 0.5f * std::sin(juce::MathConstants<double>::twoPi * 443.0 * i / 8000.0);
        vocal.setSample(0, i, v);
        band.setSample(0, i, b);
        perfect.setSample(0, i, v);
        unchanged.setSample(0, i, v + b);
    }
    const auto good = StemSeparator::measureKnownSourceQuality(perfect, vocal, {band});
    const auto forgery = StemSeparator::measureKnownSourceQuality(unchanged, vocal, {band});
    const auto split = StemSeparator::separateAudioBuffer(unchanged, 8000.0);
    REQUIRE(split.success);
    const auto bandSplit = StemSeparator::measureKnownSourceQuality(
        split.stems.at("vocals"), vocal, {band});
    REQUIRE(good.sourceCorrelation > 0.99f);
    REQUIRE(good.crossLeakage < 0.01f);
    REQUIRE(good.score > 0.98f);
    REQUIRE(forgery.score < 0.20f);
    REQUIRE(bandSplit.score < 0.20f);
    std::cout << "F46_QUALITY fixture-perfect=" << good.score
              << " unchanged-mix=" << forgery.score
              << " frequency-band-split=" << bandSplit.score
              << " model=unavailable-not-measured\n";
}

TEST_CASE("F46 cancellation routes through a real command", "[f46]") {
    JobQueue queue;
    std::atomic<bool> entered{false};
    const auto id = queue.enqueue("source_separation", "Fixture separation", 1,
        [&entered](std::function<bool()> cancelled, std::function<void(float)>,
                   std::string&, std::string&) {
            entered = true;
            for (int i = 0; i < 500 && !cancelled(); ++i)
                juce::Thread::sleep(1);
            return !cancelled();
        });
    for (int i = 0; i < 1000 && !entered.load(); ++i) juce::Thread::sleep(1);
    REQUIRE(entered.load());
    ProjectState project;
    CancelJobCommand cancel(id, &queue);
    REQUIRE(cancel.execute(project));
    Job job;
    for (int i = 0; i < 1000; ++i) {
        REQUIRE(queue.getJob(id, job));
        if (job.status == JobStatus::Cancelled) break;
        juce::Thread::sleep(1);
    }
    REQUIRE(job.status == JobStatus::Cancelled);
}
