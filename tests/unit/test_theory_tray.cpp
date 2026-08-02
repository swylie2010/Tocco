/**
 * Unit tests for Music Theory helpers: scale verification, pitch snapping,
 * and chord progression detection.
 */
#include <catch2/catch_test_macros.hpp>
#include <theory/MusicTheory.h>

using namespace MusiqueBox;

TEST_CASE("MusicTheory noteNameToPitchClass parses correctly", "[theory]") {
    REQUIRE(noteNameToPitchClass("C") == 0);
    REQUIRE(noteNameToPitchClass("c") == 0);
    REQUIRE(noteNameToPitchClass("C#") == 1);
    REQUIRE(noteNameToPitchClass("Db") == 1);
    REQUIRE(noteNameToPitchClass("eb") == 3);
    REQUIRE(noteNameToPitchClass("F#") == 6);
    REQUIRE(noteNameToPitchClass("B") == 11);
}

TEST_CASE("MusicTheory isPitchInScale checks correctly", "[theory]") {
    // C Major: C, D, E, F, G, A, B -> 0, 2, 4, 5, 7, 9, 11
    REQUIRE(isPitchInScale(60, "C", "major") == true);  // C
    REQUIRE(isPitchInScale(61, "C", "major") == false); // C#
    REQUIRE(isPitchInScale(62, "C", "major") == true);  // D
    REQUIRE(isPitchInScale(64, "C", "major") == true);  // E
    REQUIRE(isPitchInScale(65, "C", "major") == true);  // F
    
    // A minor: A, B, C, D, E, F, G -> 9, 11, 0, 2, 4, 5, 7
    REQUIRE(isPitchInScale(57, "A", "minor") == true);  // A
    REQUIRE(isPitchInScale(58, "A", "minor") == false); // Bb
    REQUIRE(isPitchInScale(60, "A", "minor") == true);  // C
}

TEST_CASE("MusicTheory snapPitchToScale snaps to scale pitches", "[theory]") {
    // C Major: C(60), D(62), E(64)...
    REQUIRE(snapPitchToScale(60, "C", "major") == 60);
    REQUIRE(snapPitchToScale(61, "C", "major") == 60); // snaps down to C
    REQUIRE(snapPitchToScale(62, "C", "major") == 62);
    REQUIRE(snapPitchToScale(63, "C", "major") == 62); // snaps to D or E (64)
}

TEST_CASE("MusicTheory detectChord detects triads and seventh chords", "[theory]") {
    // C Major Triad (60, 64, 67)
    REQUIRE(detectChord({60, 64, 67}) == "C");
    // C minor Triad (60, 63, 67)
    REQUIRE(detectChord({60, 63, 67}) == "Cm");
    // A minor Triad (57, 60, 64)
    REQUIRE(detectChord({57, 60, 64}) == "Am");
    // G Dominant 7th (59, 62, 65, 67)
    REQUIRE(detectChord({59, 62, 65, 67}) == "G7");
    // Less than 3 notes -> empty
    REQUIRE(detectChord({60, 64}) == "");
}

TEST_CASE("MusicTheory getRegionChordProgression analyzes regions", "[theory]") {
    Region r;
    r.type = RegionType::Midi;
    
    // Empty region -> empty progression
    REQUIRE(getRegionChordProgression(r) == "");
    
    // Beat 0: C Major Triad
    MidiNote n1{"n1", 60, 0.0, 1.0, 0.8f};
    MidiNote n2{"n2", 64, 0.0, 1.0, 0.8f};
    MidiNote n3{"n3", 67, 0.0, 1.0, 0.8f};
    r.midiNotes = {n1, n2, n3};
    
    REQUIRE(getRegionChordProgression(r) == "C");
    
    // Beat 4: F Major Triad (65, 69, 72)
    MidiNote n4{"n4", 65, 4.0, 1.0, 0.8f};
    MidiNote n5{"n5", 69, 4.0, 1.0, 0.8f};
    MidiNote n6{"n6", 72, 4.0, 1.0, 0.8f};
    r.midiNotes.push_back(n4);
    r.midiNotes.push_back(n5);
    r.midiNotes.push_back(n6);
    
    REQUIRE(getRegionChordProgression(r) == "C - F");
}
