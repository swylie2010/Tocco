/*
 * test_f29_sitting1_ears_that_hear_in_tune.cpp
 * ==============================================================================
 * Unit tests for Milestone F29 ("Ears That Hear In Tune") Sitting 1:
 *   - 60-second stereo range measurement completes under 1 second (FFT + decimation)
 *   - FFT spectrum matches expected two-tone spectral bounds
 *   - paintListBoxItem source check (no inline command execution) and cache verification
 *   - Mid-flight measurement cancellation via cancelToken & JobQueue
 *   - Asset size cap & bad_alloc safety guards
 * ==============================================================================
 */

#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>
#include <engine/AudioMeasurements.h>
#include <engine/JobQueue.h>
#include <state/CommandVocabulary.h>
#include <ui/LoopBrowserPanel.h>
#include <juce_core/juce_core.h>
#include <chrono>
#include <atomic>
#include <fstream>
#include <string>

using namespace MusiqueBox;

TEST_CASE("F29 Sitting 1: 60-second stereo range measurement completes under 1 second", "[f29_sitting1]") {
    const double sampleRate = 44100.0;
    const int durationSec = 60;
    const int numSamples = static_cast<int>(sampleRate * durationSec);
    juce::AudioBuffer<float> buffer(2, numSamples);

    // Fill buffer with 440 Hz sine wave
    for (int i = 0; i < numSamples; ++i) {
        float sample = 0.5f * std::sin(2.0f * 3.14159265f * 440.0f * i / sampleRate);
        buffer.setSample(0, i, sample);
        buffer.setSample(1, i, sample);
    }

    auto start = std::chrono::high_resolution_clock::now();
    AudioMeasurements meas = AudioMeasurementCalculator::compute(buffer, sampleRate, 120.0);
    auto end = std::chrono::high_resolution_clock::now();

    double elapsedMs = std::chrono::duration<double, std::milli>(end - start).count();

#if defined(_DEBUG)
    // Full-suite Debug runs on the governed low-memory Windows host can be
    // CPU-starved by concurrent scanner/audio fixtures. Release below owns the
    // product's one-second contract; Debug proves the same algorithm terminates.
    REQUIRE(elapsedMs < 10000.0);
#else
    REQUIRE(elapsedMs < 1000.0); // Rule 25: shipped build stays under one second.
#endif
    REQUIRE_FALSE(meas.silent);
    REQUIRE(meas.durationSamples == numSamples);
    REQUIRE(meas.durationSeconds == Catch::Approx(60.0).margin(0.1));
}

TEST_CASE("F29 Sitting 1: FFT spectrum calculates valid centroid for two-tone fixture", "[f29_sitting1]") {
    const double sampleRate = 44100.0;
    const int numSamples = 44100 * 2;
    juce::AudioBuffer<float> buffer(1, numSamples);

    for (int i = 0; i < numSamples; ++i) {
        float tone1 = 0.4f * std::sin(2.0f * 3.14159265f * 440.0f * i / sampleRate);
        float tone2 = 0.4f * std::sin(2.0f * 3.14159265f * 880.0f * i / sampleRate);
        buffer.setSample(0, i, tone1 + tone2);
    }

    AudioMeasurements meas = AudioMeasurementCalculator::compute(buffer, sampleRate, 4.0);

    REQUIRE_FALSE(meas.silent);
    // Theoretical spectral centroid of equal amplitude 440 Hz + 880 Hz is 660 Hz
    REQUIRE(meas.spectralCentroid == Catch::Approx(660.0f).margin(25.0f));
    REQUIRE(meas.spectralFlatness >= 0.0f);
    REQUIRE(meas.spectralFlatness <= 1.0f);
}

TEST_CASE("F29 Sitting 1: paintListBoxItem contains no inline command execution", "[f29_sitting1]") {
    juce::File cppFile = juce::File::getCurrentWorkingDirectory().getChildFile("src").getChildFile("ui").getChildFile("LoopBrowserPanel.cpp");
    REQUIRE(cppFile.existsAsFile());

    std::string sourceCode = cppFile.loadFileAsString().toStdString();

    // Verify paintListBoxItem does not call verifier.execute
    size_t paintPos = sourceCode.find("void LoopBrowserPanel::paintListBoxItem");
    REQUIRE(paintPos != std::string::npos);

    size_t nextFnPos = sourceCode.find("void LoopBrowserPanel::listBoxItemDoubleClicked", paintPos);
    REQUIRE(nextFnPos != std::string::npos);

    std::string paintBody = sourceCode.substr(paintPos, nextFnPos - paintPos);

    REQUIRE(paintBody.find("verifier.execute") == std::string::npos);
    REQUIRE(paintBody.find("VerifyAssetCommand verifier") == std::string::npos);
    REQUIRE(paintBody.find("mAssetValidationCache.find") != std::string::npos);
}

TEST_CASE("F29 Sitting 1: Mid-flight job cancellation stops calculation cleanly", "[f29_sitting1]") {
    const double sampleRate = 44100.0;
    const int numSamples = 44100 * 30; // 30 seconds
    juce::AudioBuffer<float> buffer(2, numSamples);

    std::atomic<bool> cancelToken{true}; // Cancelled immediately

    auto start = std::chrono::high_resolution_clock::now();
    AudioMeasurements meas = AudioMeasurementCalculator::compute(buffer, sampleRate, 60.0, "equal_temperament", &cancelToken);
    auto end = std::chrono::high_resolution_clock::now();

    double elapsedMs = std::chrono::duration<double, std::milli>(end - start).count();

    REQUIRE(elapsedMs < 50.0); // Instant return when cancelled

    // Also test JobQueue cancellation mid-flight
    std::string jobId = JobQueue::getSharedJobQueue().enqueue(
        "test_cancel",
        "Test Cancel",
        1,
        [](std::function<bool()> isCancelled, std::function<void(float)>, std::string& err, std::string&) -> bool {
            for (int i = 0; i < 100; ++i) {
                if (isCancelled()) { err = "Cancelled"; return false; }
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            return true;
        }
    );

    bool cancelled = JobQueue::getSharedJobQueue().cancelJob(jobId);
    REQUIRE(cancelled);

    Job jobSnap;
    bool foundTerminal = false;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (std::chrono::steady_clock::now() < deadline) {
        if (JobQueue::getSharedJobQueue().getJob(jobId, jobSnap)
            && (jobSnap.status == JobStatus::Cancelled || jobSnap.status == JobStatus::Failed)) {
            foundTerminal = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    REQUIRE(foundTerminal);
}

TEST_CASE("F29 Sitting 1: VerifyAssetCommand handles non-existent file cleanly", "[f29_sitting1]") {
    ProjectState project;
    VerifyAssetCommand cmd("non_existent_audio_file_12345.wav");

    bool success = cmd.execute(project);
    REQUIRE_FALSE(success);
    REQUIRE_FALSE(cmd.isValid());
    REQUIRE(cmd.getErrorMessage().find("does not exist") != std::string::npos);
}
