/*
==============================================================================
    F50 stage 1: a two-track chorus read out of a 100-track song.
    Resource cost: in-memory JSON projection only; no audio engine, files,
    plugin scan, service request or message loop. Before/after suite duration
    is recorded in the stage notes after running the complete suite.
==============================================================================
*/
#include <catch2/catch_test_macros.hpp>
#include <agent/FocusedMusicalContext.h>
#include <state/UndoStack.h>
#include <juce_core/juce_core.h>
using namespace MusiqueBox;

namespace {
ProjectState hundredTrackSong() {
    ProjectState song; song.projectId = "song_100";
    song.sections.push_back({"sec_chorus", "Chorus", 16.0, 8.0});
    song.tempoMap.events.push_back({"tempo_1", 0.0, 120.0, TempoCurveType::Step});
    song.tempoMap.events.push_back({"tempo_2", 20.0, 90.0, TempoCurveType::Step});
    for (int i = 0; i < 100; ++i) {
        Track track; track.id = "trk_" + std::to_string(i);
        track.name = i < 2 ? "Chorus voice " + std::to_string(i) : "Verse " + std::to_string(i);
        Region verse; verse.id = "verse_" + std::to_string(i);
        verse.startBeat = 0.0; verse.lengthBeats = 8.0;
        verse.midiNotes.push_back({"unrelated_" + std::to_string(i), 60, 0.0, 1.0});
        track.regions.push_back(verse);
        if (i < 2) {
            Region chorus; chorus.id = "chorus_" + std::to_string(i);
            chorus.startBeat = 16.0; chorus.lengthBeats = 8.0;
            for (int n = 0; n < 65; ++n) {
                MidiNote note; note.id = "c" + std::to_string(i) + "_" + std::to_string(n);
                note.pitch = 60 + n % 7; note.startBeat = n * 0.1;
                note.lyric = n == 0 ? "hold me" : "";
                chorus.midiNotes.push_back(note);
            }
            chorus.lyrics = "hold me";
            track.regions.push_back(chorus);
        }
        song.tracks.push_back(track);
    }
    song.selection.selectedTrackIds = {"trk_0", "trk_1"};
    return song;
}
juce::var selectionArgs() {
    juce::var args(new juce::DynamicObject());
    args.getDynamicObject()->setProperty("start_beat", 16.0);
    args.getDynamicObject()->setProperty("end_beat", 24.0);
    args.getDynamicObject()->setProperty("concern", "Does the chorus lift?");
    return args;
}
}

TEST_CASE("F50 stage 1: selected chorus context is bounded and pages reconstruct notes", "[f50]") {
    auto song = hundredTrackSong(); UndoStack history;
    const auto context = makeFocusedMusicalContext(song, history, selectionArgs());
    REQUIRE(context);
    const auto json = juce::JSON::toString(context.data, true);
    REQUIRE(json.getNumBytesAsUTF8() <= 8192);
    REQUIRE(json.contains("tempo_2"));
    REQUIRE(json.contains("hold me"));
    REQUIRE_FALSE(json.contains("unrelated_"));
    REQUIRE(context.data.getProperty("tracks", {}).getArray()->size() == 2);
    juce::var args(new juce::DynamicObject());
    args.getDynamicObject()->setProperty("source_revision", context.data.getProperty("source_revision", ""));
    args.getDynamicObject()->setProperty("selection_revision", context.data.getProperty("selection_revision", ""));
    args.getDynamicObject()->setProperty("region_id", "chorus_0");
    args.getDynamicObject()->setProperty("range_start_beat", 16.0);
    args.getDynamicObject()->setProperty("range_end_beat", 24.0);
    int total = 0;
    for (int offset : {0, 32, 64}) {
        args.getDynamicObject()->setProperty("offset", offset);
        const auto page = expandFocusedMusicalContext(song, args);
        REQUIRE(page);
        total += page.data.getProperty("notes", {}).getArray()->size();
    }
    REQUIRE(total == 65);
    args.getDynamicObject()->setProperty("region_id", "verse_0");
    REQUIRE_FALSE(expandFocusedMusicalContext(song, args));
    args.getDynamicObject()->setProperty("region_id", "chorus_0");
    song.tracks[0].regions[1].midiNotes[0].pitch = 72;
    REQUIRE_FALSE(expandFocusedMusicalContext(song, args));
    song.tracks[0].regions[1].midiNotes[0].pitch = 60;
    song.selection.selectedTrackIds = {"trk_0"};
    REQUIRE_FALSE(expandFocusedMusicalContext(song, args));
}

TEST_CASE("F50 stage 1: broad selection reports truncation within the same envelope", "[f50]") {
    auto song = hundredTrackSong(); UndoStack history;
    song.selection.selectedTrackIds.clear();
    for (const auto& track : song.tracks) song.selection.selectedTrackIds.push_back(track.id);
    auto args = selectionArgs();
    args.getDynamicObject()->setProperty("start_beat", 0.0);
    const auto context = makeFocusedMusicalContext(song, history, args);
    REQUIRE(context);
    REQUIRE(juce::JSON::toString(context.data, true).getNumBytesAsUTF8() <= 8192);
    REQUIRE(static_cast<bool>(context.data.getProperty("truncated", false)));
    REQUIRE(static_cast<int>(context.data.getProperty("total_selected_tracks", 0)) == 100);
}
