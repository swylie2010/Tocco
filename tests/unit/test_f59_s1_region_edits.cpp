/** F59 stage 1: Join for audio and MIDI, with actionable refusals.
 * Audio join is the exact inverse of Split: two pieces of ONE recording where
 * the second starts on the timeline, and in the recording, exactly where the
 * first stops. Anything else is refused with the reason. Fixture values are
 * hand-chosen beats at 120 BPM; no audio is decoded (state-level proof).
 */
#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>
#include <state/CommandVocabulary.h>
#include <state/UndoStack.h>

using namespace MusiqueBox;
using Catch::Approx;

// F60 prerequisite regressions: state only, no files, engine or rendering.
TEST_CASE("F59 followup: joining trimmed MIDI never revives hidden notes", "[f59repair]") {
    ProjectState song;
    Track track; track.id = "keys"; track.type = TrackType::Midi;
    Region a; a.id = "a"; a.type = RegionType::Midi; a.lengthBeats = 2;
    MidiNote note; note.id = "hidden"; note.startBeat = 3; note.lengthBeats = 0.5;
    a.midiNotes.push_back(note);
    note.id = "crossing"; note.startBeat = 1.5; note.lengthBeats = 2;
    a.midiNotes.push_back(note);
    Region b; b.id = "b"; b.type = RegionType::Midi; b.startBeat = 2; b.lengthBeats = 2;
    note.id = "before"; note.startBeat = -2; note.lengthBeats = 0.5;
    b.midiNotes.push_back(note);
    track.regions = {a, b}; song.tracks.push_back(track);
    UndoStack stack;
    REQUIRE(stack.executeCommand(std::make_unique<JoinRegionsCommand>("keys", "a", "b"), song));
    const auto& joined = song.tracks[0].regions[0];
    REQUIRE(joined.midiNotes.size() == 1);
    CHECK(joined.midiNotes[0].id == "crossing");
    CHECK(joined.midiNotes[0].lengthBeats == Approx(0.5));
    REQUIRE(stack.undo(song));
    REQUIRE(song.tracks[0].regions.size() == 2);
    CHECK(song.tracks[0].regions[0].midiNotes.size() == 2);
    CHECK(song.tracks[0].regions[0].midiNotes[1].lengthBeats == Approx(2));
}

TEST_CASE("F59 followup: ordinary trim preserves absolute controller time", "[f59repair]") {
    ProjectState song;
    Track track; track.id = "keys"; track.type = TrackType::Midi;
    Region r; r.id = "r"; r.type = RegionType::Midi; r.startBeat = 4; r.lengthBeats = 4;
    r.controllerEvents.push_back({"pedal", 1.5, 0, 64, 127});
    track.regions.push_back(r); song.tracks.push_back(track);
    UndoStack stack;
    REQUIRE(stack.executeCommand(std::make_unique<TrimRegionCommand>("r", 5, 8), song));
    CHECK(song.tracks[0].regions[0].controllerEvents[0].beat == Approx(0.5));
    REQUIRE(stack.undo(song));
    CHECK(song.tracks[0].regions[0].controllerEvents[0].beat == Approx(1.5));
}

namespace {
ProjectState audioSong() {
    ProjectState song;
    Track track; track.id = "vox"; track.name = "Vox"; track.type = TrackType::Audio;
    Region region; region.id = "take"; region.name = "Verse vocal"; region.type = RegionType::Audio;
    region.fileReference = "audio/verse.wav"; region.startBeat = 8.0; region.lengthBeats = 8.0;
    region.clipStartBeat = 2.0; region.fadeInBeats = 0.5; region.fadeOutBeats = 1.0;
    track.regions.push_back(region);
    song.tracks.push_back(track);
    return song;
}

std::string joinError(ProjectState& song, const std::string& a, const std::string& b) {
    UndoStack stack;
    REQUIRE_FALSE(stack.executeCommand(std::make_unique<JoinRegionsCommand>("vox", a, b), song));
    return stack.getLastErrorMsg();
}
} // namespace

TEST_CASE("F59 s1: split then join gives back the original audio region", "[f59s1][join]") {
    auto song = audioSong();
    UndoStack stack;
    std::string second;
    REQUIRE(stack.executeCommand(std::make_unique<SplitRegionCommand>("take", 11.0), song, &second));
    REQUIRE(song.tracks[0].regions.size() == 2);
    // Arguments in the "wrong" order still join by time.
    REQUIRE(stack.executeCommand(std::make_unique<JoinRegionsCommand>("vox", second, "take"), song));
    REQUIRE(song.tracks[0].regions.size() == 1);
    const auto& joined = song.tracks[0].regions[0];
    CHECK(joined.id == "take");
    CHECK(joined.name == "Verse vocal");
    CHECK(joined.startBeat == Approx(8.0));
    CHECK(joined.lengthBeats == Approx(8.0));
    CHECK(joined.clipStartBeat == Approx(2.0));
    CHECK(joined.fadeInBeats == Approx(0.5));
    CHECK(joined.fadeOutBeats == Approx(1.0));
    REQUIRE(stack.undo(song));
    REQUIRE(song.tracks[0].regions.size() == 2);
}

TEST_CASE("F59 s1: audio join refuses pieces that do not continue one recording", "[f59s1][join]") {
    auto song = audioSong();
    UndoStack stack;
    std::string second;
    REQUIRE(stack.executeCommand(std::make_unique<SplitRegionCommand>("take", 12.0), song, &second));

    auto gap = song;
    findRegion(gap, second).second->startBeat = 13.0; // a one-beat gap on the timeline
    CHECK(joinError(gap, "take", second).find("starts exactly where") != std::string::npos);

    auto skipped = song;
    findRegion(skipped, second).second->clipStartBeat += 1.0; // a beat of the recording left out
    CHECK(joinError(skipped, "take", second).find("continue the recording") != std::string::npos);

    auto other = song;
    findRegion(other, second).second->fileReference = "audio/chorus.wav";
    CHECK(joinError(other, "take", second).find("different recordings") != std::string::npos);

    auto looped = song;
    findRegion(looped, "take").second->loopEnabled = true;
    CHECK(joinError(looped, "take", second).find("loop") != std::string::npos);
}

TEST_CASE("F59 s1: join refusals name what is wrong", "[f59s1][join]") {
    auto song = audioSong();
    CHECK(joinError(song, "take", "ghost").find("'ghost'") != std::string::npos);
    CHECK(joinError(song, "take", "take").find("two different regions") != std::string::npos);
    Region midi; midi.id = "keys"; midi.type = RegionType::Midi; midi.startBeat = 16.0;
    song.tracks[0].regions.push_back(midi);
    CHECK(joinError(song, "take", "keys").find("audio region and a MIDI region") != std::string::npos);
    UndoStack stack;
    REQUIRE_FALSE(stack.executeCommand(std::make_unique<JoinRegionsCommand>("nowhere", "take", "keys"), song));
    CHECK(stack.getLastErrorMsg().find("'nowhere'") != std::string::npos);
}

TEST_CASE("F59 s1: MIDI join keeps both regions' notes AND controller data", "[f59s1][join]") {
    ProjectState song;
    Track track; track.id = "vox"; track.type = TrackType::Midi;
    Region a; a.id = "a"; a.type = RegionType::Midi; a.startBeat = 0.0; a.lengthBeats = 4.0;
    Region b = a; b.id = "b"; b.startBeat = 6.0; // MIDI may join across a gap
    MidiNote n; n.id = "n1"; n.startBeat = 1.0; a.midiNotes.push_back(n);
    n.id = "n2"; n.startBeat = 0.5; b.midiNotes.push_back(n);
    MidiControllerEvent pedal; pedal.id = "cc_9"; pedal.beat = 0.25; pedal.value = 127;
    b.controllerEvents.push_back(pedal);
    track.regions = {a, b};
    song.tracks.push_back(track);
    UndoStack stack;
    REQUIRE(stack.executeCommand(std::make_unique<JoinRegionsCommand>("vox", "a", "b"), song));
    const auto& joined = song.tracks[0].regions[0];
    CHECK(joined.lengthBeats == Approx(10.0));
    REQUIRE(joined.midiNotes.size() == 2);
    CHECK(joined.midiNotes[1].startBeat == Approx(6.5));
    REQUIRE(joined.controllerEvents.size() == 1);   // was silently dropped before F59
    CHECK(joined.controllerEvents[0].beat == Approx(6.25));
}

// ---------------------------------------------------------------------------
// Edge drag: plain = trim (changes WHAT plays), Alt = stretch (changes HOW LONG
// the same material takes). Expected numbers: stretching 8 beats to 12 is
// k = 1.5, so a recording treated as made at 120 BPM is now treated as made at
// 180 BPM (the same seconds of audio fill 1.5x the beats), and every position
// measured in source beats (clip start, take offsets) scales by 1.5 too.
// ---------------------------------------------------------------------------

TEST_CASE("F59 s1: stretch keeps the audio content and changes its length", "[f59s1][stretch]") {
    auto song = audioSong();
    song.bpm = 120.0;
    UndoStack stack;
    REQUIRE(stack.executeCommand(std::make_unique<StretchRegionCommand>("take", 8.0, 20.0), song));
    const auto& r = song.tracks[0].regions[0];
    CHECK(r.startBeat == Approx(8.0));
    CHECK(r.lengthBeats == Approx(12.0));
    CHECK(r.loopOriginalBpm == Approx(180.0));
    CHECK(r.clipStartBeat == Approx(3.0));
    CHECK(r.fadeInBeats == Approx(0.75));
    // Same seconds of source on both sides: 8 beats at 120 = 12 beats at 180 = 4 s.
    CHECK(r.lengthBeats * 60.0 / r.loopOriginalBpm == Approx(8.0 * 60.0 / 120.0));
    REQUIRE(stack.undo(song));
    CHECK(song.tracks[0].regions[0].lengthBeats == Approx(8.0));
    CHECK(song.tracks[0].regions[0].loopOriginalBpm == Approx(0.0));
}

TEST_CASE("F59 s1: trim and stretch of the same edge give different regions", "[f59s1][stretch]") {
    auto trimmed = audioSong(), stretched = audioSong();
    UndoStack a, b;
    REQUIRE(a.executeCommand(std::make_unique<TrimRegionCommand>("take", 8.0, 12.0), trimmed));
    REQUIRE(b.executeCommand(std::make_unique<StretchRegionCommand>("take", 8.0, 12.0), stretched));
    const auto& t = trimmed.tracks[0].regions[0];
    const auto& s = stretched.tracks[0].regions[0];
    CHECK(t.lengthBeats == Approx(4.0));
    CHECK(s.lengthBeats == Approx(4.0));
    CHECK(t.loopOriginalBpm == Approx(0.0));   // trim: half the recording, same speed
    CHECK(s.loopOriginalBpm == Approx(60.0));  // stretch: all of it, twice as fast
}

TEST_CASE("F59 s1: MIDI stretch scales notes and controllers from the anchor", "[f59s1][stretch]") {
    ProjectState song;
    Track track; track.id = "keys"; track.type = TrackType::Midi;
    Region r; r.id = "m"; r.type = RegionType::Midi; r.startBeat = 4.0; r.lengthBeats = 4.0;
    MidiNote n; n.id = "n"; n.startBeat = 1.0; n.lengthBeats = 1.0; r.midiNotes.push_back(n);
    MidiControllerEvent cc; cc.id = "cc"; cc.beat = 2.0; r.controllerEvents.push_back(cc);
    track.regions.push_back(r);
    song.tracks.push_back(track);
    UndoStack stack;
    // Left-edge Alt drag: the END stays at beat 8, the start moves to 0 (k = 2).
    REQUIRE(stack.executeCommand(std::make_unique<StretchRegionCommand>("m", 0.0, 8.0), song));
    const auto& out = song.tracks[0].regions[0];
    CHECK(out.startBeat == Approx(0.0));
    CHECK(out.midiNotes[0].startBeat == Approx(2.0));
    CHECK(out.midiNotes[0].lengthBeats == Approx(2.0));
    CHECK(out.controllerEvents[0].beat == Approx(4.0));
}

TEST_CASE("F59 s1: stretch refuses what it cannot do honestly", "[f59s1][stretch]") {
    auto song = audioSong();
    UndoStack stack;
    auto refused = [&](std::unique_ptr<Command> c, const std::string& word) {
        REQUIRE_FALSE(stack.executeCommand(std::move(c), song));
        CHECK(stack.getLastErrorMsg().find(word) != std::string::npos);
    };
    refused(std::make_unique<StretchRegionCommand>("take", 8.0, 50.0), "4x");    // k = 5.25
    refused(std::make_unique<StretchRegionCommand>("take", 8.0, 9.0), "4x");     // k = 0.125
    refused(std::make_unique<StretchRegionCommand>("take", 9.0, 9.0), "invalid");
    refused(std::make_unique<StretchRegionCommand>("ghost", 0.0, 4.0), "'ghost'");
    song.tracks[0].regions[0].loopEnabled = true;
    refused(std::make_unique<StretchRegionCommand>("take", 8.0, 12.0), "loop");
}

// 2026-10-07, after Sowily tried the build: "I have held ALT and dragged the edge...
// nothing noticeable happened except the edge dragged." His song held a region
// recorded at 120 BPM now playing at 153.08 -- stretched, and nothing said so.
TEST_CASE("F59 s1: a stretch says what it did and stays visible", "[f59s1][stretch]") {
    auto song = audioSong();
    song.bpm = 120.0;
    Take take; take.takeId = "t1"; take.sourceBpm = 120.0;
    song.tracks[0].regions[0].takes = {take};
    song.tracks[0].regions[0].activeTakeId = "t1";
    CHECK(regionStretchPercent(song.tracks[0].regions[0]) == 0);   // never stretched: no label
    UndoStack stack;
    REQUIRE(stack.executeCommand(std::make_unique<StretchRegionCommand>("take", 8.0, 18.24), song));
    CHECK(stack.getLastResultMessage().find("128%") != std::string::npos);
    CHECK(stack.getLastResultMessage().find("same pitch") != std::string::npos);
    CHECK(regionStretchPercent(song.tracks[0].regions[0]) == 128);
    // Sowily's own numbers: 153.08 BPM over a 120 BPM recording.
    Region his = song.tracks[0].regions[0]; his.loopOriginalBpm = 153.08448;
    CHECK(regionStretchPercent(his) == 128);
}

TEST_CASE("AI abilities nobody offers are refused by name, not silently", "[f59s1][ai]") {
    // No AI service runs in this test process. The command used to report success
    // and do nothing; now it says why.
    ProjectState song;
    UndoStack stack;
    REQUIRE_FALSE(stack.executeCommand(std::make_unique<RequestServiceCapabilityCommand>(
        "singing_voice", "suggest_part", "trk_1", 0.0, 16.0), song));
    CHECK(stack.getLastErrorMsg().find("No AI service") != std::string::npos);
    CHECK_FALSE(aiCapabilityRefusal("suggest_part").empty());
}
