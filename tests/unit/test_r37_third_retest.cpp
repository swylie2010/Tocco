/*
 * test_r37_third_retest.cpp -- repairs from Claude2's retest of 0.1.4 and from Sowily's first real
 * song (2026-11-06). Sowily: "We should do repairs first since we know them."
 *
 * N32: audio with no known tempo must not be stamped with the song's tempo. It plays at its own
 * speed, so the song's tempo can be set to match it without stretching it. Each case here names
 * a shape that must keep its old meaning, so the repair cannot quietly spread.
 */
#include <catch2/catch_test_macros.hpp>
#include "TestFixtures.h"
#include <agent/McpToolSets.h>
#include <agent/ValueRules.h>
#include <state/MidiTimelineExport.h>
#include <cmath>
#include <state/CommandVocabulary.h>
#include <state/SectionPlacement.h>
#include <juce_audio_formats/juce_audio_formats.h>

using namespace MusiqueBox;

namespace {

/** Writes one second of silence; the name decides what Tocco can guess about its tempo. */
juce::File writeSecond(const juce::String& name) {
    // WHY a per-run name: a run that crashed must not leave a file the next run mistakes for its own.
    juce::File file = juce::File::getSpecialLocation(juce::File::tempDirectory).getNonexistentChildFile("tocco_r37_" + name.upToLastOccurrenceOf(".", false, false), ".wav");
    file.deleteFile();
    juce::AudioBuffer<float> audio(2, 44100);
    audio.clear();
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::AudioFormatWriter> writer(
        wav.createWriterFor(new juce::FileOutputStream(file), 44100, 2, 16, {}, 0));
    REQUIRE(writer != nullptr);
    writer->writeFromAudioSampleBuffer(audio, 0, audio.getNumSamples());
    return file;
}

/** Imports the file into a fresh 120 BPM song and returns the region it made. */
Region importInto(ProjectState& project, UndoStack& stack, const juce::File& file,
                  double requestedBpm = 0.0, const std::string& policy = "") {
    project.bpm = 120.0;
    REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("t", "Vocal", TrackType::Audio), project));
    const std::string path = file.getFullPathName().toStdString();
    REQUIRE(stack.executeCommand(
        std::make_unique<ImportAudioFileCommand>("t", path, 0.0, "r", requestedBpm, policy), project));
    return findTrack(project, "t")->regions[0];
}

} // namespace

TEST_CASE("Audio of unknown tempo is not locked to the song's tempo", "[r37]") {
    ProjectState project; UndoStack stack(10);
    const Region region = importInto(project, stack, writeSecond("vocal_no_tempo.wav"));
    REQUIRE(region.loopOriginalBpm == 0.0);
    REQUIRE(region.name.find("[Tempo-locked]") == std::string::npos);
    REQUIRE(stack.getLastResultMessage().find("its own speed") != std::string::npos);
    REQUIRE(region.lengthBeats == 2.0);   // one second at 120 BPM
}

TEST_CASE("A stated tempo and an explicit ignore keep their meaning", "[r37]") {
    SECTION("a tempo the caller states is stamped") {
        ProjectState project; UndoStack stack(10);
        REQUIRE(importInto(project, stack, writeSecond("vocal_stated.wav"), 134.0).loopOriginalBpm == 134.0);
    }
    SECTION("an explicit ignore is a decision, and stays locked") {
        ProjectState project; UndoStack stack(10);
        const Region region = importInto(project, stack, writeSecond("vocal_ignored.wav"), 0.0, "ignore");
        REQUIRE(region.loopOriginalBpm == 120.0);
        REQUIRE(region.name.find("[Tempo-locked]") != std::string::npos);
    }
}

namespace {
ArrangementSection sectionAt(double start, double length) {
    ArrangementSection section;
    section.startBeat = start;
    section.lengthBeats = length;
    return section;
}
} // namespace

TEST_CASE("Add Section finds free space instead of covering a section", "[r37]") {
    SECTION("an empty song takes the playhead") {
        const auto spot = findSectionSpot({}, 8.0, 16.0);
        REQUIRE(spot.startBeat == 8.0);
        REQUIRE(spot.lengthBeats == 16.0);
    }
    SECTION("inside a section it steps past that section") {
        REQUIRE(findSectionSpot({sectionAt(0, 32)}, 12.0, 16.0).startBeat == 32.0);
    }
    SECTION("sections that fill the song put it at the end") {
        REQUIRE(findSectionSpot({sectionAt(16, 16), sectionAt(0, 16)}, 4.0, 16.0).startBeat == 32.0);
    }
    SECTION("a small gap shrinks it rather than overlap the next section") {
        const auto spot = findSectionSpot({sectionAt(0, 8), sectionAt(12, 8)}, 8.0, 16.0);
        REQUIRE(spot.startBeat == 8.0);
        REQUIRE(spot.lengthBeats == 4.0);
    }
}

TEST_CASE("Impossible values are refused with a sentence", "[r37]") {
    ProjectState song;
    const auto args = [](const char* json) { return juce::JSON::parse(juce::String(json)); };
    CHECK_FALSE(valueRuleRefusal("add_midi_controller_event", args(R"({"type":0,"num":500,"value":1})"), song).empty());
    CHECK_FALSE(valueRuleRefusal("add_midi_controller_event", args(R"({"type":0,"num":1,"value":500})"), song).empty());
    CHECK_FALSE(valueRuleRefusal("add_midi_controller_event", args(R"({"type":1,"value":9})"), song).empty());
    CHECK_FALSE(valueRuleRefusal("add_midi_controller_event", args(R"({"type":7,"value":1})"), song).empty());
    CHECK(valueRuleRefusal("add_midi_controller_event", args(R"({"type":0,"num":64,"value":127})"), song).empty());
    CHECK(valueRuleRefusal("add_midi_controller_event", args(R"({"type":1,"value":-0.5})"), song).empty());
    CHECK_FALSE(valueRuleRefusal("create_midi_region", args(R"({"length_beats":0})"), song).empty());
    CHECK_FALSE(valueRuleRefusal("set_audio_region_gain", args(R"({"gain":-1})"), song).empty());
    CHECK_FALSE(valueRuleRefusal("set_audio_region_fades", args(R"({"fade_in_beats":-1,"fade_out_beats":0})"), song).empty());
    CHECK_FALSE(valueRuleRefusal("set_track_instrument", args(R"({"attack":99})"), song).empty());
    CHECK(valueRuleRefusal("set_track_instrument", args(R"({"attack":0.5,"sustain":0.8})"), song).empty());
}

TEST_CASE("A send cannot land on a MIDI track", "[r37]") {
    ProjectState song; UndoStack stack(10);
    REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("a", "A", TrackType::Audio), song));
    REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("m", "M", TrackType::Midi), song));
    const auto refused = valueRuleRefusal("set_aux_send",
        juce::JSON::parse(R"({"track_id":"a","target_track_id":"m","send_level_db":0})"), song);
    REQUIRE(refused.find("MIDI") != std::string::npos);
}

TEST_CASE("The doorway costs almost nothing and reaches every tool", "[r37]") {
    const auto list = mcp_tool_sets::doorwayToolsList();
    REQUIRE(list["tools"].size() == 2);
    INFO(juce::JSON::toString(list, true).length() << " characters");
    CHECK(juce::JSON::toString(list, true).length() < 2000);   // about 500 tokens, against 42,000

    const auto call = juce::JSON::parse(R"({"id":7,"params":{"name":"run_tool",
        "arguments":{"name":"set_tempo","arguments":{"bpm":134}}}})");
    const auto inner = mcp_tool_sets::unwrapRunTool(call);
    CHECK(inner["id"] == juce::var(7));
    CHECK(inner["method"].toString() == "tools/call");
    CHECK(inner["params"]["name"].toString() == "set_tempo");
    CHECK(static_cast<int>(inner["params"]["arguments"]["bpm"]) == 134);
}

TEST_CASE("A MIDI tempo ramp is one event per 16th note, and keeps its length", "[r37]") {
    ProjectState song;
    song.bpm = 120.0;
    TempoEvent ramp;   ramp.startBeat = 0.0;   ramp.bpm = 60.0;   ramp.curveType = TempoCurveType::LinearRamp;
    TempoEvent end;    end.startBeat = 12.0;   end.bpm = 120.0;   end.curveType = TempoCurveType::Step;
    song.tempoMap.events = {ramp, end};

    int rounded = 0;
    const auto file = songMidiFile(song, rounded);
    int tempoEvents = 0;
    double seconds = 0.0, secondsPerQuarter = 0.5, lastTick = 0.0;
    for (const auto* holder : *file.getTrack(0)) {
        const auto& message = holder->message;
        if (!message.isTempoMetaEvent()) continue;
        seconds += (message.getTimeStamp() - lastTick) / 960.0 * secondsPerQuarter;
        lastTick = message.getTimeStamp();
        secondsPerQuarter = message.getTempoSecondsPerQuarterNote();
        ++tempoEvents;
    }
    CHECK(tempoEvents <= 12 * 4 + 3);
    const double expected = song.tempoMap.beatsToSecondsSpan(0.0, 12.0, song.bpm);
    INFO(seconds << " against " << expected);
    CHECK(std::abs(seconds - expected) < 0.01);
}
