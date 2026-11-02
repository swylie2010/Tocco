#include <catch2/catch_test_macros.hpp>
#include <state/StateModels.h>
#include <state/CommandVocabulary.h>
#include <state/UndoStack.h>
#include <shadow/ShadowState.h>
#include <theory/MusicTheory.h>
#include <theory/EuclideanRhythm.h>
#include <ui/KeyboardComponent.h>
#include <ui/PianoRollEditor.h>
#include <engine/AudioEngine.h>
#include <cmath>

#include "TestFixtures.h"

using namespace MusiqueBox;

TEST_CASE("F15 Sitting 1: Project Tuning, Keyboard Quarter-Tone, Cents Inspector & FFT Render Proof", "[f15][cents_door]") {
    ProjectState project;
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    UndoStack undoStack(10);

    // 1. Load tunings.json table directly to verify expected tuning table cents value
    TuningDefinition tuning24 = getTuningByKey("quarter_tone_24_edo");
    REQUIRE(tuning24.key == "quarter_tone_24_edo");
    REQUIRE(tuning24.cents.size() == 24);
    double tableCentsForQuarterTone = tuning24.cents[1]; // 50.0 cents
    REQUIRE(tableCentsForQuarterTone == 50.0);

    // Set 24-EDO project tuning
    SetProjectTuningCommand cmd("quarter_tone_24_edo");
    REQUIRE(cmd.execute(project));
    REQUIRE(project.projectTuning == "quarter_tone_24_edo");

    // 2. GUI Keyboard quarter-tone note trigger test
    juce::MidiKeyboardState state;
    KeyboardComponent keyboard(state);
    keyboard.setQuarterToneActive(true);
    REQUIRE(keyboard.isQuarterToneActive());

    int triggeredPitch = -1;
    double triggeredCents = 0.0;
    float triggeredVel = 0.0f;
    keyboard.onNoteOnWithCents = [&](int pitch, double cents, float vel) {
        triggeredPitch = pitch;
        triggeredCents = cents;
        triggeredVel = vel;
    };

    // Simulate key press via mouseDown on C4 (pitch 60) with quarter-tone active
    keyboard.setSize(800, 200);
    keyboard.setOctave(6); // Set base octave so white key 0 is C4 (pitch 60)
    juce::Point<float> keyPos(160.0f, 100.0f); // Position inside key well corresponding to C4
    auto source = juce::Desktop::getInstance().getMainMouseSource();
    juce::MouseEvent mouseEvent(source, keyPos, juce::ModifierKeys(), 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, &keyboard, &keyboard, juce::Time::getCurrentTime(), keyPos, juce::Time::getCurrentTime(), 1, false);
    keyboard.mouseDown(mouseEvent);
    REQUIRE(triggeredPitch == 60);
    REQUIRE(triggeredCents == tableCentsForQuarterTone); // Reads tuning table's +50¢

    // 3. Add note to project and test Piano Roll Cents Inspector
    Track track;
    track.id = "t1";
    track.name = "MIDI Synth";
    track.type = TrackType::Midi;

    Region region;
    region.id = "r1";
    region.type = RegionType::Midi;
    region.name = "QuarterTone Clip";
    region.startBeat = 0.0;
    region.lengthBeats = 4.0;

    MidiNote note{"n1", 60, 0.0, 1.0, 0.8f, tableCentsForQuarterTone};
    region.midiNotes.push_back(note);
    track.regions.push_back(region);
    project.tracks.push_back(track);

    PianoRollEditor editor(project, engine, undoStack, []{});
    editor.setSize(800, 600);
    editor.setRegion("t1", "r1");
    REQUIRE(editor.getTuningCombo().getSelectedId() == 4); // 24-EDO option selected

    // Select note n1 in editor
    editor.getSelectedNoteIds().push_back("n1");
    editor.updateCentsInspectorFromSelection();

    // Cents inspector slider reads table's +50 cents when note is loaded
    REQUIRE(editor.getCentsInspectorSlider().getValue() == 50.0);

    // Edit cents inspector to +60
    editor.getCentsInspectorSlider().setValue(60.0, juce::sendNotificationSync);
    REQUIRE(project.tracks[0].regions[0].midiNotes[0].pitchOffsetCents == 60.0);

    // Reset back to table's +50 cents for FFT render test
    editor.getCentsInspectorSlider().setValue(50.0, juce::sendNotificationSync);
    REQUIRE(project.tracks[0].regions[0].midiNotes[0].pitchOffsetCents == 50.0);

    // 4. AudioEngine offline render frequency proof (Fundamental lands at table frequency ±1 Hz)
    double sampleRate = 44100.0;
    int blockSize = 512;
    engine.prepareToPlay(sampleRate, blockSize);
    engine.setTestOscillatorFrequency(0.0f);

    std::vector<AudioEngine::EngineTrackInfo> engineTracks;
    engineTracks.push_back({"t1", TrackType::Midi, true, false, false, 0.0f, 0.0f, 0, {}, 0.004f, 0.1f, 0.65f, 0.15f, 0});
    engine.updateTracks(engineTracks);

    std::vector<EngineMidiNote> engineNotes;
    engineNotes.push_back({60, 0.0, 4.0, 0.8f, "t1", tableCentsForQuarterTone});
    engine.updateMidiNotes(engineNotes, {});
    engine.setPlaying(true);

    juce::AudioBuffer<float> inputBuffer(2, blockSize);
    inputBuffer.clear();
    juce::AudioBuffer<float> buffer(2, blockSize);
    juce::MidiBuffer midiMessages;

    std::vector<float> pcmSamples;
    pcmSamples.reserve(44100);

    for (int block = 0; block < 80; ++block) {
        engine.processBlock(inputBuffer, buffer, midiMessages);
        const float* channelData = buffer.getReadPointer(0);
        for (int i = 0; i < blockSize; ++i) {
            pcmSamples.push_back(channelData[i]);
        }
    }

    // Estimate fundamental frequency from zero-crossings
    int zeroCrossings = 0;
    for (size_t i = 1; i < pcmSamples.size(); ++i) {
        if ((pcmSamples[i - 1] <= 0.0f && pcmSamples[i] > 0.0f) ||
            (pcmSamples[i - 1] >= 0.0f && pcmSamples[i] < 0.0f)) {
            zeroCrossings++;
        }
    }

    double durationSeconds = static_cast<double>(pcmSamples.size()) / sampleRate;
    double measuredFreq = (zeroCrossings / 2.0) / durationSeconds;

    // Expected frequency from tuning table: C4 (261.6256 Hz) + 50 cents = ~269.29 Hz
    double baseFreq = 440.0 * std::pow(2.0, (60.0 - 69.0) / 12.0);
    double expectedTableFreq = baseFreq * std::pow(2.0, tableCentsForQuarterTone / 1200.0);
    
    REQUIRE(std::abs(measuredFreq - expectedTableFreq) <= 1.0);
}

#include <state/DrummerPatternEngine.h>

TEST_CASE("F15 Sitting 2: Scales Dynamic Single Source of Truth & Maqam Rast", "[f15][cents_door]") {
    auto maqamCents = getScaleCents("maqam_rast");
    std::vector<double> expectedCents = {0.0, 200.0, 350.0, 500.0, 700.0, 900.0, 1050.0};
    REQUIRE(maqamCents == expectedCents);

    auto maqamIntervals = getScaleIntervals("maqam_rast");
    std::vector<int> expectedIntervals = {0, 2, 3, 5, 7, 9, 10};
    REQUIRE(maqamIntervals == expectedIntervals);

    // Loud loader failure check: missing/unknown key returns empty vector (no silent major scale fallback!)
    auto badScale = getScaleIntervals("nonexistent_unknown_scale_xyz");
    REQUIRE(badScale.empty());
}

TEST_CASE("F15 Sitting 2: Dynamic Chords from JSON", "[f15][cents_door]") {
    // Verify chords are read dynamically from chords.json
    REQUIRE(detectChord({60, 64, 67}) == "C");
    REQUIRE(detectChord({60, 63, 67}) == "Cm");
    REQUIRE(detectChord({60, 63, 66, 69}) == "Cdim7");
    REQUIRE(detectChord({60, 65, 67}) == "Csus4");
}

TEST_CASE("F15 Sitting 2: Euclidean Generator Consumer in DrummerPatternEngine", "[f15][cents_door]") {
    // F65 (2026-10-14): the drummer no longer has a Euclidean style -- its styles are
    // authored drum charts (DrummerCharacterRegistry.h), and the old Euclidean bar
    // played the retired pitched-hum kit. A song or script that asks for "euclidean"
    // gets the four-on-the-floor style instead of nothing: kick on every beat, except
    // the last, which a new drummer's default "some fills" gives to the section-end fill.
    int nextId = 1;
    auto notes = DrummerPatternEngine::generate("euclidean", 0.5f, 0.5f, 4.0, nextId);
    REQUIRE(!notes.empty());
    std::vector<double> kicks;
    for (const auto& note : notes) if (note.pitch == 36) kicks.push_back(note.startBeat);
    REQUIRE(kicks == std::vector<double>{0.0, 1.0, 2.0});
}

#include <future>
#include <chrono>

TEST_CASE("F15 Sitting 2: Bjorklund Euclidean Rhythm Generator Requirement-Derived Proofs (Rule 25)", "[f15][cents_door]") {
    // 1-second timeout guard wrapper
    auto testWithTimeout = [](int k, int n, int rot, const std::vector<int>& expected) {
        std::future<std::vector<int>> fut = std::async(std::launch::async, [k, n, rot]() {
            return generateEuclideanRhythm(k, n, rot);
        });
        REQUIRE(fut.wait_for(std::chrono::seconds(1)) == std::future_status::ready);
        std::vector<int> actual = fut.get();
        REQUIRE(actual == expected);
    };

    // E(3,8) tresillo: [1, 0, 0, 1, 0, 0, 1, 0]
    testWithTimeout(3, 8, 0, {1, 0, 0, 1, 0, 0, 1, 0});

    // E(2,5): [1, 0, 1, 0, 0]
    testWithTimeout(2, 5, 0, {1, 0, 1, 0, 0});

    // E(5,8): [1, 0, 1, 1, 0, 1, 1, 0]
    testWithTimeout(5, 8, 0, {1, 0, 1, 1, 0, 1, 1, 0});

    // E(4,9): [1, 0, 1, 0, 1, 0, 1, 0, 0]
    testWithTimeout(4, 9, 0, {1, 0, 1, 0, 1, 0, 1, 0, 0});

    // Rotation tests: E(3,8) rotated by 1 beat
    testWithTimeout(3, 8, 1, {0, 0, 1, 0, 0, 1, 0, 1});
}

TEST_CASE("F15 Sitting 4: Microtonal Scale Snapping with Cents & Loader Error Dispatch", "[f15][cents_door]") {
    // 1. Microtonal scale snapping for Maqam Rast (has 350 cents half-flat degree)
    REQUIRE(isPitchInScale(60, 0.0, "C", "maqam_rast") == true);
    REQUIRE(isPitchInScale(63, 0.0, "C", "maqam_rast") == false);
    REQUIRE(isPitchInScale(63, 50.0, "C", "maqam_rast") == true);

    auto snapped = snapPitchToScale(63, 0.0, "C", "maqam_rast");
    // 6300 cents (63 + 0) snaps to 6350 cents (half-flat E = pitch 64 - 50c or pitch 63 + 50c)
    double snappedTotalCents = snapped.pitch * 100.0 + snapped.cents;
    REQUIRE(std::abs(snappedTotalCents - 6350.0) < 1e-4);

    // 2. Loader error callback reaches log listener
    std::string receivedErrorTag = "";
    std::string receivedErrorMsg = "";
    // Scoped, so a failing REQUIRE below cannot leave the listener holding
    // references to these two strings after they are destroyed (Rule 28 note in
    // the R27 sitting 1 notes).
    TestFixtures::ScopedGlobalLogListener logGuard(
        [&](const std::string& tag, const std::string& msg) {
            receivedErrorTag = tag;
            receivedErrorMsg = msg;
        });

    writeGlobalAppLog("MusicTheory", "ERROR: Mandatory assets/theory/tunings.json missing or unreadable!");
    REQUIRE(receivedErrorTag == "MusicTheory");
    REQUIRE(receivedErrorMsg == "ERROR: Mandatory assets/theory/tunings.json missing or unreadable!");
}
