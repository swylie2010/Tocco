/**
 * test_f43_sitting1_import_analysis.cpp — Rule 25 Proof Suite for F43 Sitting 1
 *
 * Tests in-DAW MIR song analysis (SongAnalyzer), envelope autocorrelation tempo estimation,
 * Krumhansl-Schmuckler key profile matching, AdoptAnalysisCommand, and downbeat dragging.
 */
#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>
#include <engine/SongAnalyzer.h>
#include <state/CommandVocabulary.h>
#include <state/StateModels.h>
#include <state/UndoStack.h>
#include <engine/AudioEngine.h>
#include <cmath>

using namespace MusiqueBox;

TEST_CASE("F43 Sitting 1: SongAnalyzer MIR Analysis on Known Audio Fixture", "[f43][f43_sitting1]") {
    double sampleRate = 44100.0;
    double targetBpm = 130.0;
    int numSamples = static_cast<int>(sampleRate * 4.0); // 4 seconds
    juce::AudioBuffer<float> buffer(1, numSamples);
    buffer.clear();
    float* ptr = buffer.getWritePointer(0);

    // Synthesize 130 BPM transient beat clicks (every 60.0 / 130.0 = ~0.4615 seconds)
    double beatInterval = 60.0 / targetBpm;
    int beatSamples = static_cast<int>(sampleRate * beatInterval);

    for (int i = 0; i < numSamples; ++i) {
        if (i % beatSamples < 441) { // 10ms click
            float t = static_cast<float>(i % beatSamples) / 44100.0f;
            ptr[i] = 0.8f * std::sin(2.0f * 3.14159265f * 880.0f * t) * (1.0f - t * 100.0f);
        }
        // Add subtle C major triad tone (261.63 Hz C4, 329.63 Hz E4, 392.00 Hz G4)
        float sec = static_cast<float>(i) / 44100.0f;
        float chordTone = 0.1f * std::sin(2.0f * 3.14159265f * 261.63f * sec)
                        + 0.1f * std::sin(2.0f * 3.14159265f * 329.63f * sec)
                        + 0.1f * std::sin(2.0f * 3.14159265f * 392.00f * sec);
        ptr[i] += chordTone;
    }

    SongAnalysisData analysis = SongAnalyzer::analyzeAudioBuffer(buffer, sampleRate);

    REQUIRE(analysis.hasAnalysis);
    REQUIRE(analysis.detectedBpm == Catch::Approx(130.0).margin(2.0));
    REQUIRE(analysis.bpmConfidence > 0.5f);
    REQUIRE(analysis.detectedKeyRoot == "C");
    REQUIRE(analysis.detectedKeyMode == "major");
    REQUIRE(!analysis.detectedTempoEvents.empty());
    REQUIRE(!analysis.detectedChords.empty());
    REQUIRE(!analysis.sectionMarkers.empty());
}

TEST_CASE("F43 Sitting 1: AdoptAnalysisCommand and UpdateDetectedDownbeatCommand", "[f43][f43_sitting1]") {
    ProjectState project;
    UndoStack undoStack;

    project.bpm = 120.0;
    project.keyRoot = "A";
    project.keyScale = "minor";

    SongAnalysisData data;
    data.hasAnalysis = true;
    data.detectedBpm = 130.0;
    data.detectedKeyRoot = "C";
    data.detectedKeyMode = "major";

    TempoEvent ev0;
    ev0.id = "tempo_ev_1";
    ev0.startBeat = 0.0;
    ev0.bpm = 130.0;
    ev0.curveType = TempoCurveType::Step;

    TempoEvent ev1;
    ev1.id = "tempo_ev_2";
    ev1.startBeat = 4.0;
    ev1.bpm = 135.0;
    ev1.curveType = TempoCurveType::Step;

    data.detectedTempoEvents = { ev0, ev1 };
    project.songAnalysis = data;

    // 1. Execute AdoptAnalysisCommand
    AdoptAnalysisCommand adoptCmd;
    REQUIRE(adoptCmd.execute(project));
    REQUIRE(project.bpm == 130.0);
    REQUIRE(project.keyRoot == "C");
    REQUIRE(project.keyScale == "major");
    REQUIRE(project.tempoMap.events.size() == 2);
    REQUIRE(project.tempoMap.events[0].bpm == 130.0);

    // Undo AdoptAnalysisCommand
    REQUIRE(adoptCmd.undo(project));
    REQUIRE(project.bpm == 120.0);
    REQUIRE(project.keyRoot == "A");
    REQUIRE(project.keyScale == "minor");

    // Re-execute adopt
    REQUIRE(adoptCmd.execute(project));

    // 2. Drag / Update Detected Downbeat
    UpdateDetectedDownbeatCommand updateCmd(1, 4.5, 138.0);
    REQUIRE(updateCmd.execute(project));
    REQUIRE(project.songAnalysis.detectedTempoEvents[1].startBeat == 4.5);
    REQUIRE(project.songAnalysis.detectedTempoEvents[1].bpm == 138.0);
    REQUIRE(project.tempoMap.events[1].startBeat == 4.5);
    REQUIRE(project.tempoMap.events[1].bpm == 138.0);

    // Undo UpdateDetectedDownbeatCommand
    REQUIRE(updateCmd.undo(project));
    REQUIRE(project.songAnalysis.detectedTempoEvents[1].startBeat == 4.0);
    REQUIRE(project.songAnalysis.detectedTempoEvents[1].bpm == 135.0);
}

TEST_CASE("F43 Sitting 1: SongAnalysis Data Serialization Round-Trip", "[f43][f43_sitting1]") {
    SongAnalysisData orig;
    orig.hasAnalysis = true;
    orig.sourceFilePath = "assets/fixtures/test.wav";
    orig.detectedBpm = 128.5;
    orig.bpmConfidence = 0.92f;
    orig.detectedKeyRoot = "G";
    orig.detectedKeyMode = "minor";
    orig.keyConfidence = 0.88f;

    TempoEvent ev{"ev1", 0.0, 128.5, TempoCurveType::Step};
    orig.detectedTempoEvents.push_back(ev);

    DetectedChordMarker chord{0.0, 0.0, "Gm", 0.95f};
    orig.detectedChords.push_back(chord);

    SectionMarker sec{"sec1", "Intro", 0.0, 0.0};
    orig.sectionMarkers.push_back(sec);

    std::string jsonStr = SongAnalyzer::toJson(orig);
    REQUIRE(!jsonStr.empty());

    SongAnalysisData roundTrip = SongAnalyzer::fromJson(jsonStr);
    REQUIRE(roundTrip.hasAnalysis == orig.hasAnalysis);
    REQUIRE(roundTrip.sourceFilePath == orig.sourceFilePath);
    REQUIRE(roundTrip.detectedBpm == orig.detectedBpm);
    REQUIRE(roundTrip.detectedKeyRoot == orig.detectedKeyRoot);
    REQUIRE(roundTrip.detectedKeyMode == orig.detectedKeyMode);
    REQUIRE(roundTrip.detectedTempoEvents.size() == 1);
    REQUIRE(roundTrip.detectedChords.size() == 1);
    REQUIRE(roundTrip.sectionMarkers.size() == 1);
}
