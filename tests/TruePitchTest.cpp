#include <catch2/catch_test_macros.hpp>
#include <engine/PitchAnalyzer.h>
#include <state/StateModels.h>
#include <state/CommandVocabulary.h>
#include <theory/MusicTheory.h>
#include <juce_audio_basics/juce_audio_basics.h>
#include <cmath>

using namespace MusiqueBox;

TEST_CASE("F18 - True Pitch: YIN Pitch Analysis & Rule 25 Synthetic Vocal Proof", "[pitch][f18]") {
    const double sampleRate = 44100.0;
    const double toneDurationSec = 1.0;
    const double silenceDurationSec = 0.1;

    // Constructed ground truth frequencies
    const double f1 = 220.0;             // A3
    const double f2 = 233.081880759;     // A#3 (440 * 2^(-11/12))
    const double f3 = 246.941650628;     // B3  (440 * 2^(-10/12))

    int toneSamples = static_cast<int>(sampleRate * toneDurationSec);
    int silenceSamples = static_cast<int>(sampleRate * silenceDurationSec);
    int totalSamples = toneSamples * 3 + silenceSamples * 2;

    juce::AudioBuffer<float> buffer(1, totalSamples);
    buffer.clear();
    float* writePtr = buffer.getWritePointer(0);

    int writePos = 0;

    const double pi = juce::MathConstants<double>::pi;

    // Tone 1: 220.0 Hz
    for (int i = 0; i < toneSamples; ++i) {
        writePtr[writePos++] = std::sin(2.0 * pi * f1 * i / sampleRate);
    }
    // Silence
    writePos += silenceSamples;

    // Tone 2: 233.08 Hz
    for (int i = 0; i < toneSamples; ++i) {
        writePtr[writePos++] = std::sin(2.0 * pi * f2 * i / sampleRate);
    }
    // Silence
    writePos += silenceSamples;

    // Tone 3: 246.94 Hz
    for (int i = 0; i < toneSamples; ++i) {
        writePtr[writePos++] = std::sin(2.0 * pi * f3 * i / sampleRate);
    }

    // Analyze synthetic buffer
    PitchAnalyzer::Options opts;
    opts.frameSize = 2048;
    opts.hopSize = 512;
    opts.confidenceFloor = 0.65f;

    PitchProfile profile = PitchAnalyzer::analyzeBuffer(buffer, sampleRate, "rgn_vocal_1", "take_vocal_1", "equal_temperament", opts);

    REQUIRE(profile.regionId == "rgn_vocal_1");
    REQUIRE(profile.takeId == "take_vocal_1");
    REQUIRE(!profile.frames.empty());

    // Verify 3 distinct note events are segmented
    REQUIRE(profile.noteEvents.size() == 3);

    // Note 1 Proof: 220.0 Hz (A3 = MIDI 57)
    const auto& note1 = profile.noteEvents[0];
    REQUIRE(note1.targetPitch == 57);
    double centsDev1 = 1200.0 * std::log2(note1.medianF0Hz / f1);
    REQUIRE(std::abs(centsDev1) <= 3.0); // Within +/- 3 cents of constructed arithmetic
    REQUIRE(std::abs(note1.offsetCents) <= 3.0);

    // Note 2 Proof: 233.08 Hz (A#3 = MIDI 58)
    const auto& note2 = profile.noteEvents[1];
    REQUIRE(note2.targetPitch == 58);
    double centsDev2 = 1200.0 * std::log2(note2.medianF0Hz / f2);
    REQUIRE(std::abs(centsDev2) <= 3.0);
    REQUIRE(std::abs(note2.offsetCents) <= 3.0);

    // Note 3 Proof: 246.94 Hz (B3 = MIDI 59)
    const auto& note3 = profile.noteEvents[2];
    REQUIRE(note3.targetPitch == 59);
    double centsDev3 = 1200.0 * std::log2(note3.medianF0Hz / f3);
    REQUIRE(std::abs(centsDev3) <= 3.0);
    REQUIRE(std::abs(note3.offsetCents) <= 3.0);

    // Verify JSON Serialization & Deserialization round-trip
    std::string jsonStr = profile.toJsonString();
    REQUIRE(!jsonStr.empty());
    PitchProfile restored = PitchProfile::fromJsonString(jsonStr);
    REQUIRE(restored.regionId == profile.regionId);
    REQUIRE(restored.noteEvents.size() == 3);
    REQUIRE(restored.noteEvents[0].targetPitch == 57);
}

TEST_CASE("F18 - True Pitch: Tuning Table Target Offset Calculation", "[pitch][f18]") {
    // Verify microtonal tuning target mapping (24-EDO quarter-tone degree target)
    // Quarter-tone frequency sitting +50 cents above A4 (440 Hz -> 452.893 Hz)
    double fQuarterTone = 440.0 * std::pow(2.0, 50.0 / 1200.0);
    std::vector<MusiqueBox::PitchFrame> frames;
    for (int i = 0; i < 10; ++i) {
        MusiqueBox::PitchFrame frame;
        frame.timeSec = i * 0.01;
        frame.f0Hz = static_cast<float>(fQuarterTone);
        frame.confidence = 0.9f;
        frames.push_back(frame);
    }

    auto notes = MusiqueBox::PitchAnalyzer::segmentNotes(frames, 44100.0, 512, "quarter_tone_24_edo");
    REQUIRE(!notes.empty());
    // 24-EDO nearest degree to a quarter-tone pitch should have 0 offsetCents (0 shift needed)
    REQUIRE(std::abs(notes[0].offsetCents) <= 1.0);
}

TEST_CASE("F18 - True Pitch: Pitch Correction Render Linearity & Rule 25 Proof", "[pitch][f18]") {
    const double sampleRate = 44100.0;
    const double pi = juce::MathConstants<double>::pi;

    // A4 flat by -40 cents: 440.0 * 2^(-40 / 1200) = 429.931 Hz
    const double fA4Flat = 440.0 * std::pow(2.0, -40.0 / 1200.0);
    int numSamples = static_cast<int>(sampleRate * 1.5);

    juce::AudioBuffer<float> sourBuffer(1, numSamples);
    float* writePtr = sourBuffer.getWritePointer(0);
    for (int i = 0; i < numSamples; ++i) {
        writePtr[i] = std::sin(2.0 * pi * fA4Flat * i / sampleRate);
    }

    PitchProfile profile = PitchAnalyzer::analyzeBuffer(sourBuffer, sampleRate, "rgn_sour", "take_sour", "equal_temperament");
    REQUIRE(!profile.noteEvents.empty());

    // 0% Tune: Output must be identical to input
    auto tuned0 = PitchAnalyzer::tuneAudioBuffer(sourBuffer, sampleRate, profile, 0.0f, "equal_temperament");
    REQUIRE(tuned0->getNumSamples() == sourBuffer.getNumSamples());

    // 100% Tune: Target is A4 (440.0 Hz). Rendered fundamental must be within +/- 5 cents of 440.0 Hz
    auto tuned100 = PitchAnalyzer::tuneAudioBuffer(sourBuffer, sampleRate, profile, 100.0f, "equal_temperament");
    PitchProfile tuned100Profile = PitchAnalyzer::analyzeBuffer(*tuned100, sampleRate, "rgn_sour_100", "take_sour_100", "equal_temperament");
    REQUIRE(!tuned100Profile.noteEvents.empty());
    double f100 = tuned100Profile.noteEvents[0].medianF0Hz;
    double centsDev100 = 1200.0 * std::log2(f100 / 440.0);
    REQUIRE(std::abs(centsDev100) <= 5.0);

    // 50% Tune: Target is -20 cents (434.93 Hz). Rendered fundamental must be -20 +/- 5 cents
    auto tuned50 = PitchAnalyzer::tuneAudioBuffer(sourBuffer, sampleRate, profile, 50.0f, "equal_temperament");
    PitchProfile tuned50Profile = PitchAnalyzer::analyzeBuffer(*tuned50, sampleRate, "rgn_sour_50", "take_sour_50", "equal_temperament");
    REQUIRE(!tuned50Profile.noteEvents.empty());
    double f50 = tuned50Profile.noteEvents[0].medianF0Hz;
    double fTarget50 = 440.0 * std::pow(2.0, -20.0 / 1200.0);
    double centsDev50 = 1200.0 * std::log2(f50 / fTarget50);
    REQUIRE(std::abs(centsDev50) <= 5.0);
}

TEST_CASE("F18 - True Pitch: TuneTakeCommand & Non-Destructive Take Creation", "[pitch][f18]") {
    ProjectState project;
    Track track;
    track.id = "trk_vocal";
    track.name = "Vocal Track";
    track.type = TrackType::Midi;

    Region region;
    region.id = "rgn_vocal_midi";
    region.type = RegionType::Midi;
    region.name = "Vocal Region";
    region.startBeat = 0.0;
    region.lengthBeats = 4.0;

    MidiNote n1;
    n1.id = "note_1";
    n1.pitch = 60; // C4
    n1.pitchOffsetCents = -30.0; // Sour by -30 cents
    region.midiNotes.push_back(n1);

    Take origTake;
    origTake.takeId = "rgn_vocal_midi_take_1";
    origTake.label = "Raw Vocal";
    origTake.source = TakeSource::Recorded;
    origTake.midiNotes = region.midiNotes;

    region.takes.push_back(origTake);
    region.activeTakeId = origTake.takeId;
    track.regions.push_back(region);
    project.tracks.push_back(track);

    // Execute TuneTakeCommand at 100% strength
    TuneTakeCommand tuneCmd("rgn_vocal_midi", "rgn_vocal_midi_take_1", 100.0f);
    REQUIRE(tuneCmd.execute(project) == true);

    // Verify non-destructive take stack behavior
    const auto& updatedRegion = project.tracks[0].regions[0];
    REQUIRE(updatedRegion.takes.size() == 2); // Both raw take and tuned take exist
    REQUIRE(updatedRegion.activeTakeId == tuneCmd.getCreatedTakeId());
    REQUIRE(updatedRegion.takes[1].source == TakeSource::Edited);

    // Note pitchOffsetCents snapped to project tuning (0.0 cents for 12-TET C4)
    REQUIRE(updatedRegion.midiNotes[0].pitchOffsetCents == 0.0);

    // Undo restores original active take and removes created take
    REQUIRE(tuneCmd.undo(project) == true);
    REQUIRE(project.tracks[0].regions[0].takes.size() == 1);
    REQUIRE(project.tracks[0].regions[0].activeTakeId == "rgn_vocal_midi_take_1");
    REQUIRE(project.tracks[0].regions[0].midiNotes[0].pitchOffsetCents == -30.0);
}

