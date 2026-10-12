#include "MessageDispatchProof.h"
#include <catch2/catch_test_macros.hpp>
#include <state/StateModels.h>
#include <state/CommandVocabulary.h>
#include <state/UndoStack.h>
#include <ui/PitchEditorComponent.h>
#include <engine/PitchAnalyzer.h>
#include <engine/JobQueue.h>
#include <juce_audio_formats/juce_audio_formats.h>

#include <chrono>
#include <thread>

using namespace MusiqueBox;

namespace {
Job waitForLatestJob(const std::string& kind)
{
    auto& queue = JobQueue::getSharedJobQueue();
    std::string jobId;
    for (const auto& candidate : queue.listJobs()) {
        if (candidate.kind == kind) jobId = candidate.jobId;
    }
    REQUIRE_FALSE(jobId.empty());

    Job snapshot;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (std::chrono::steady_clock::now() < deadline) {
        if (queue.getJob(jobId, snapshot)
            && snapshot.status != JobStatus::Queued
            && snapshot.status != JobStatus::Running) {
            return snapshot;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    FAIL("Timed out waiting for " + kind);
    return snapshot;
}

void pumpMessageThreadOnce()
{
    pumpProofMessages(50);
}
} // namespace

TEST_CASE("F37 Sitting 2 — Pitch Editor Surface & Take Non-Destructiveness (Rule 25 Proof)", "[f37][sitting2]") {
    juce::ScopedJuceInitialiser_GUI guiInit;

    ProjectState project;
    UndoStack undoStack;

    // Create a 1.0s mono audio file at 44100Hz with a sine wave 40 cents flat of A4 (440Hz)
    // 40 cents flat: 440 * 2^(-40/1200) = 429.932 Hz
    double sampleRate = 44100.0;
    int numSamples = static_cast<int>(sampleRate * 1.0);
    double targetFreqHz = 440.0 * std::pow(2.0, -40.0 / 1200.0); // ~429.93 Hz

    juce::AudioBuffer<float> buffer(1, numSamples);
    auto* writePtr = buffer.getWritePointer(0);
    for (int i = 0; i < numSamples; ++i) {
        writePtr[i] = std::sin(2.0 * juce::MathConstants<double>::pi * targetFreqHz * (i / sampleRate));
    }

    juce::File tempDir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                             .getNonexistentChildFile("tocco-f37-pitch", {}, false);
    REQUIRE(tempDir.createDirectory());
    juce::File origFile = tempDir.getChildFile("test_f37_flat_vocal.wav");
    
    juce::WavAudioFormat wavFormat;
    std::unique_ptr<juce::AudioFormatWriter> writer(wavFormat.createWriterFor(
        new juce::FileOutputStream(origFile), sampleRate, 1, 16, {}, 0));
    REQUIRE(writer != nullptr);
    writer->writeFromAudioSampleBuffer(buffer, 0, numSamples);
    writer.reset();

    juce::MemoryBlock origBytes;
    origFile.loadFileAsData(origBytes);

    // R22: audio is resolved relative to the project's folder. This fixture had
    // no folder, so its own source file stopped resolving and the analysis found
    // nothing. Naming the folder the .wav is in restores the precondition.
    project.projectFilePath = tempDir.getChildFile("test_f37.tocco").getFullPathName().toStdString();

    // Setup ProjectState track and region
    Track track;
    track.id = "t1";
    track.name = "Vocal Track";
    track.type = TrackType::Audio;

    Region region;
    region.id = "r1";
    region.type = RegionType::Audio;
    region.startBeat = 0.0;
    region.lengthBeats = 4.0;
    region.fileReference = origFile.getFullPathName().toStdString();

    Take origTake;
    origTake.takeId = "take_1";
    origTake.label = "Recorded Vocal";
    origTake.fileReference = region.fileReference;
    origTake.source = TakeSource::Recorded;

    region.takes.push_back(origTake);
    region.activeTakeId = "take_1";

    track.regions.push_back(region);
    project.tracks.push_back(track);
    project.nextTakeId = 2;

    // Instantiate PitchEditorComponent
    PitchEditorComponent pitchEditor(project, undoStack, nullptr);
    pitchEditor.setBounds(0, 0, 800, 600);
    pitchEditor.setRegion("t1", "r1");

    const Job analysis = waitForLatestJob("pitch_analyze");
    REQUIRE(analysis.status == JobStatus::Done);
    REQUIRE_FALSE(analysis.resultRef.empty());
    for (int i = 0; i < 10 && pitchEditor.getProfile().noteEvents.empty(); ++i) {
        pumpMessageThreadOnce();
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    const auto& profile = pitchEditor.getProfile();
    REQUIRE(!profile.noteEvents.empty());

    // Quantize / Drag detected note to exact A4 (MIDI pitch 69) and set 100% strength
    pitchEditor.setSelectedNoteIndex(0);
    pitchEditor.quantizeToScale();
    pitchEditor.setCorrectionStrength(100.0f);

    // Execute tuning and create new take
    std::string affectedRegionId = pitchEditor.applyTuningAndCreateTake();
    REQUIRE(affectedRegionId == "r1");
    const Job tuning = waitForLatestJob("pitch_tune");
    REQUIRE(tuning.status == JobStatus::Done);
    REQUIRE_FALSE(tuning.resultRef.empty());
    REQUIRE(juce::File(tuning.resultRef).existsAsFile());
    for (int i = 0; i < 10 && project.tracks[0].regions[0].takes.size() < 2; ++i) {
        pumpMessageThreadOnce();
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    // Assert a new take was added to region (take_2), leaving take_1 intact
    auto [targetTrack, targetRegion] = findRegion(project, "r1");
    REQUIRE(targetRegion != nullptr);
    REQUIRE(targetRegion->takes.size() == 2);
    REQUIRE(targetRegion->activeTakeId != "take_1");
    REQUIRE(targetRegion->takes[0].fileReference == origFile.getFullPathName().toStdString());

    // Assert original recording file is byte-identical
    juce::MemoryBlock postBytes;
    origFile.loadFileAsData(postBytes);
    REQUIRE(origBytes == postBytes);

    // Measure the frequency of the tuned output audio buffer
    juce::AudioFormatManager formatManager;
    formatManager.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> reader(formatManager.createReaderFor(juce::File(tuning.resultRef)));
    REQUIRE(reader != nullptr);

    juce::AudioBuffer<float> tunedBuffer(1, static_cast<int>(reader->lengthInSamples));
    reader->read(&tunedBuffer, 0, static_cast<int>(reader->lengthInSamples), 0, true, true);

    auto tunedProfile = PitchAnalyzer::analyzeBuffer(tunedBuffer, sampleRate, "r1", "take_2");
    REQUIRE(!tunedProfile.noteEvents.empty());

    // Measured frequency should be within 5 cents of target A4 (440.0 Hz)
    double measuredF0 = tunedProfile.noteEvents[0].medianF0Hz;
    double centsError = std::abs(1200.0 * std::log2(measuredF0 / 440.0));
    REQUIRE(centsError <= 5.0);

    // Clean up temporary test files
    tempDir.deleteRecursively();
}
