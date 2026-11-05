/*
 * test_r32_harmony.cpp -- R32 bug 4: an AI must be able to read the harmony of MIDI parts.
 *
 * On 2026-11-03 (Sowily's second computer) an 8-bar piano part, C-G-Am-F-C-G-F-C, 56 notes,
 * came back from get_selected_musical_context with "detected_chords: []", while
 * request_musical_options named all eight chords. The context only ever reported chords from
 * audio analysis. These tests rebuild that exact part and require one chord per bar, in bars
 * and quarter-note beats, read from the notes.
 */
#include <catch2/catch_test_macros.hpp>
#include <agent/FocusedMusicalContext.h>
#include <state/UndoStack.h>
#include <engine/AudioMeasurements.h>

using namespace MusiqueBox;

namespace {

/** One bar's chord as whole-note blocks (root position, middle register) plus a melody note. */
void addBar(Region& region, int bar, std::vector<int> pitches, int melody) {
    const double start = bar * 4.0;
    int n = 0;
    for (int p : pitches) {
        MidiNote note;
        note.id = "n" + std::to_string(bar) + "_" + std::to_string(n++);
        note.pitch = p; note.startBeat = start; note.lengthBeats = 4.0; note.velocity = 0.7f;
        region.midiNotes.push_back(note);
    }
    if (melody >= 0) {   // a melody note on beat 3: must not hide the chord under it
        MidiNote tune;
        tune.id = "m" + std::to_string(bar);
        tune.pitch = melody; tune.startBeat = start + 2.0; tune.lengthBeats = 1.0; tune.velocity = 0.8f;
        region.midiNotes.push_back(tune);
    }
}

ProjectState pianoPart(bool withMelody) {
    ProjectState project;
    Track piano;
    piano.id = "trk_piano"; piano.type = TrackType::Midi;
    Region region;
    region.id = "rgn_piano"; region.type = RegionType::Midi; region.startBeat = 0.0; region.lengthBeats = 32.0;
    const std::vector<std::vector<int>> bars = {{60, 64, 67}, {55, 59, 62}, {57, 60, 64}, {53, 57, 60},
                                                {60, 64, 67}, {55, 59, 62}, {53, 57, 60}, {60, 64, 67}};
    for (int b = 0; b < 8; ++b) addBar(region, b, bars[b], withMelody ? 74 + (b % 3) : -1);
    piano.regions.push_back(region);
    project.tracks.push_back(piano);
    project.selection.selectedRegionIds = {"rgn_piano"};
    return project;
}

std::vector<std::string> labelsOf(const juce::var& harmony) {
    std::vector<std::string> out;
    if (auto* rows = harmony["detected_chords"].getArray())
        for (const auto& r : *rows) if (r["source"].toString() == "midi_notes") out.push_back(r["label"].toString().toStdString());
    return out;
}

} // namespace

TEST_CASE("R32 bug 4: the 11-03 piano part reads back as eight chords, one per bar",
          "[r32][r32_harmony]") {
    ProjectState project = pianoPart(false);
    UndoStack history;
    const auto context = makeFocusedMusicalContext(project, history, juce::var());
    INFO(context.error);
    REQUIRE(context);
    const juce::var harmony = context.data["harmony"];
    INFO(juce::JSON::toString(harmony).toStdString());
    CHECK(labelsOf(harmony) == std::vector<std::string>{"C", "G", "Am", "F", "C", "G", "F", "C"});
    const auto* rows = harmony["detected_chords"].getArray();
    REQUIRE(rows != nullptr);
    CHECK(static_cast<int>((*rows)[2]["bar"]) == 3);              // bars counted from 1
    CHECK(static_cast<double>((*rows)[2]["beat"]) == 8.0);        // and placed in quarter-note beats
    CHECK(harmony["timebase"].toString().contains("quarter_note_beats"));
}

TEST_CASE("R32 bug 4: a melody over the chords does not hide them", "[r32][r32_harmony]") {
    ProjectState project = pianoPart(true);
    UndoStack history;
    const auto context = makeFocusedMusicalContext(project, history, juce::var());
    REQUIRE(context);
    INFO(juce::JSON::toString(context.data["harmony"]).toStdString());
    CHECK(labelsOf(context.data["harmony"]) == std::vector<std::string>{"C", "G", "Am", "F", "C", "G", "F", "C"});
}

TEST_CASE("R32 retest: listen says 'not identified', not 'unpitched', for a sound it cannot read",
          "[r32][r32_harmony]") {
    const int sampleRate = 44100;
    juce::AudioBuffer<float> sound(1, sampleRate * 2);
    juce::Random rnd(7);
    for (int i = 0; i < sound.getNumSamples(); ++i) sound.setSample(0, i, (rnd.nextFloat() * 2.0f - 1.0f) * 0.3f);
    const juce::var heard = AudioMeasurementCalculator::compute(sound, sampleRate, 4.0).toVar();
    INFO(juce::JSON::toString(heard).toStdString());
    CHECK_FALSE(static_cast<bool>(heard["unpitched"]));                 // no false claim about the music
    CHECK(heard["pitch_status"].toString() == "not_identified");
    CHECK(heard["tonal_centre"].toString() == "Not identified");
    CHECK(heard["pitch_note"].toString().contains("get_selected_musical_context"));
    // Inside Tocco the old meaning survives a round trip, so expectation checks behave as before.
    CHECK(AudioMeasurements::fromVar(heard).unpitched);

    juce::AudioBuffer<float> silence(1, sampleRate);
    silence.clear();
    const juce::var quiet = AudioMeasurementCalculator::compute(silence, sampleRate, 4.0).toVar();
    CHECK(static_cast<bool>(quiet["unpitched"]));
    CHECK(quiet["pitch_status"].toString() == "silent");
}