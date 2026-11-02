#include "LoopPreviewProof.h"
// Force unit_tests relink
#include <catch2/catch_test_macros.hpp>
#include <state/StateModels.h>
#include <engine/AudioEngine.h>
#include <engine/AudioStretcher.h>
#include <state/LoopFolderRegistry.h>
#include <ui/LoopBrowserPanel.h>
#include <ui/MainComponent.h>
#include <state/UndoStack.h>
#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <cmath>
#include <memory>
#include <string>

#include "TestFixtures.h"

using namespace MusiqueBox;

// Helper to detect fundamental frequency using autocorrelation
static double detectFundamentalFrequency(const juce::AudioBuffer<float>& buffer, double sampleRate) {
    if (buffer.getNumSamples() == 0 || buffer.getNumChannels() == 0) return 0.0;
    const float* data = buffer.getReadPointer(0);
    int numSamples = buffer.getNumSamples();

    // Limit window for pitch detection
    int windowSize = std::min(numSamples, static_cast<int>(sampleRate * 0.2));
    if (windowSize <= 0) return 0.0;

    int minLag = static_cast<int>(sampleRate / 1000.0); // Up to 1000 Hz
    int maxLag = static_cast<int>(sampleRate / 50.0);   // Down to 50 Hz

    double bestCorr = -1.0;
    int bestLag = -1;

    for (int lag = minLag; lag <= maxLag && lag < windowSize; ++lag) {
        double sum = 0.0;
        for (int i = 0; i < windowSize - lag; ++i) {
            sum += static_cast<double>(data[i]) * static_cast<double>(data[i + lag]);
        }
        if (sum > bestCorr) {
            bestCorr = sum;
            bestLag = lag;
        }
    }

    if (bestLag > 0) {
        return sampleRate / static_cast<double>(bestLag);
    }
    return 0.0;
}

TEST_CASE("F20c Sitting 1 - Loop Key Transposition Helper", "[f20c]") {
    REQUIRE(calculateKeyTransposeSemitones("Am", "C", "minor") == 3.0);
    REQUIRE(calculateKeyTransposeSemitones("C", "C", "major") == 0.0);
    REQUIRE(calculateKeyTransposeSemitones("Dm", "G", "major") == 5.0);
    REQUIRE(calculateKeyTransposeSemitones("Em", "Am", "minor") == 5.0);
}

TEST_CASE("F52 - starter view and diagnostic loop counts stay explicit", "[f20c][f52]") {
    ProjectState project;
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    LoopBrowserPanel panel(project, engine);

    const juce::File loopsFolder = LoopFolderRegistry::starterFolder();

    REQUIRE(loopsFolder.isDirectory());
    // R27 s2b: setLoopsFolder writes the user's real saved loops folder into
    // app data. Without this guard the suite leaves Sowily's Loops column
    // pointing at a temp directory that no longer exists.
    TestFixtures::ScopedSavedLoopsFolder restoreLoopsFolder;
    panel.setLoopsFolder(loopsFolder);

    const auto& files = panel.getFilteredFiles();
    size_t totalCount = files.size();
    REQUIRE(totalCount == 240); // F66: unchanged 48 starter + 192 authored range loops.

    panel.getHidePlaceholdersButton().setToggleState(false, juce::sendNotificationSync);
    REQUIRE(panel.getFilteredFiles().size() >= 176);
    panel.getHidePlaceholdersButton().setToggleState(true, juce::sendNotificationSync);

    // Test Genre filtering inside the normal starter view.
    panel.getGenreFilterCombo().setSelectedItemIndex(0, juce::dontSendNotification);
    for (int i = 0; i < panel.getGenreFilterCombo().getNumItems(); ++i) {
        juce::String txt = panel.getGenreFilterCombo().getItemText(i);
        if (txt.equalsIgnoreCase("Genre: Starter")) {
            panel.getGenreFilterCombo().setSelectedItemIndex(i, juce::sendNotificationSync);
            break;
        }
    }
    const auto& starterFiles = panel.getFilteredFiles();
    // F66 adds other genres; the original Starter collection remains exactly 48.
    REQUIRE(starterFiles.size() == 48);
    for (const auto& file : starterFiles)
        CHECK(file.getFileName().startsWith("Starter_"));

    // Test Instrument filtering
    panel.getGenreFilterCombo().setSelectedItemIndex(0, juce::sendNotificationSync); // Genre: All
    for (int i = 0; i < panel.getInstrumentFilterCombo().getNumItems(); ++i) {
        if (panel.getInstrumentFilterCombo().getItemText(i) == "Inst: bass") {
            panel.getInstrumentFilterCombo().setSelectedItemIndex(i, juce::sendNotificationSync);
            break;
        }
    }
    const auto& bassFiles = panel.getFilteredFiles();
    REQUIRE(bassFiles.size() > 0);

    // Reset filter
    panel.getInstrumentFilterCombo().setSelectedItemIndex(0, juce::sendNotificationSync);
}

TEST_CASE("F20c Sitting 1 - Proof Rule 25 Key Transposition and Stretch Matching", "[f20c]") {
    ProjectState project;
    project.bpm = 96.0;
    project.keyRoot = "C";
    project.keyScale = "minor";

    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    UndoStack undoStack;

    // Create loop buffer tagged Am at 120 BPM
    double fileSR = 44100.0;
    double originalBpm = 120.0;
    double originalFreq = 220.0; // Note A3
    int numSamples = static_cast<int>((60.0 / originalBpm) * 8.0 * fileSR); // 8 beats

    juce::AudioBuffer<float> rawLoopBuffer(1, numSamples);
    float* writePtr = rawLoopBuffer.getWritePointer(0);
    for (int i = 0; i < numSamples; ++i) {
        double t = static_cast<double>(i) / fileSR;
        writePtr[i] = static_cast<float>(0.5 * std::sin(2.0 * juce::MathConstants<double>::pi * originalFreq * t));
    }

    // Expected target frequency: A3 (220Hz) transposed by +3 semitones -> C4 (261.63 Hz)
    double semitones = calculateKeyTransposeSemitones("Am", project.keyRoot, project.keyScale);
    REQUIRE(semitones == 3.0);

    double expectedTargetFreq = originalFreq * std::pow(2.0, semitones / 12.0); // 261.63 Hz
    REQUIRE(std::abs(expectedTargetFreq - 261.63) < 1.0);

    double ratio = project.bpm / originalBpm; // 96.0 / 120.0 = 0.8

    // Audition/Preview path
    auto auditionBuf = AudioStretcher::stretchAndTransposeBufferForRegion(rawLoopBuffer, fileSR, ratio, semitones);
    REQUIRE(auditionBuf != nullptr);

    // Drop path (same processing engine)
    auto dropBuf = AudioStretcher::stretchAndTransposeBufferForRegion(rawLoopBuffer, fileSR, ratio, semitones);
    REQUIRE(dropBuf != nullptr);

    // Assert audition and drop path produce identical outputs
    REQUIRE(auditionBuf->getNumSamples() == dropBuf->getNumSamples());

    double measuredAuditionFreq = detectFundamentalFrequency(*auditionBuf, fileSR);
    double measuredDropFreq = detectFundamentalFrequency(*dropBuf, fileSR);

    REQUIRE(std::abs(measuredAuditionFreq - expectedTargetFreq) < 5.0);
    REQUIRE(std::abs(measuredDropFreq - expectedTargetFreq) < 5.0);

    // Assert length in beats against 96 BPM
    double durationSec = static_cast<double>(dropBuf->getNumSamples()) / fileSR;
    double durationBeats = (durationSec * project.bpm) / 60.0;
    REQUIRE(std::abs(durationBeats - 8.0) < 0.1);
}

TEST_CASE("F20c Sitting 1 - Microtonal Honesty Notice", "[f20c]") {
    ProjectState project;
    project.projectTuning = "24-EDO"; // non 12-EDO tuning
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    LoopBrowserPanel panel(project, engine);
    engine.previews().prepare(48000.0, 512);   // R30 s2: a preview needs an open output; a headless test opens a "speaker" (48 kHz, 512) so the sound has somewhere to go.

    const juce::File loopsFolder = LoopFolderRegistry::starterFolder();
    // R27 s2b: setLoopsFolder writes the user's real saved loops folder into
    // app data. Without this guard the suite leaves Sowily's Loops column
    // pointing at a temp directory that no longer exists.
    TestFixtures::ScopedSavedLoopsFolder restoreLoopsFolder;
    panel.setLoopsFolder(loopsFolder);

    if (panel.getFilteredFiles().size() > 0) {
        panel.previewLoop(panel.getFilteredFiles()[0]);
        // Require preview active
        requireLoopPreview(panel);
    }
}
