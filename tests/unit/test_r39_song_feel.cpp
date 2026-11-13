/*
 * test_r39_song_feel.cpp -- R39: how a song walks (normal, half-time), read from its drums or given by the person.
 *
 * Sowily, 2026-11-12: "it is safe to ask if it unable to determine ... If an instrument begins and the system detects
 * halftime, it seems reasonable to start that way. But maybe there can be some sort of after check, in case it gets it
 * wrong?" Several cases here exist to FAIL a reader that always answers: a snare on every beat, two bars, a vocal alone.
 */
#include <catch2/catch_test_macros.hpp>
#include "TestFixtures.h"
#include <shadow/ShadowState.h>
#include <state/CommandVocabulary.h>
#include <state/FitChecks.h>
#include <state/SongFeel.h>
#include <state/SongFeelCommand.h>
#include <state/UndoStack.h>

using namespace MusiqueBox;
using namespace MusiqueBox::song_feel;

namespace {

/** `bars` bars of strong snare hits on the given beats (1-based, as a drummer counts), plus kick on 1. */
std::vector<DrumHit> snareOn(std::initializer_list<int> beats, int bars) {
    std::vector<DrumHit> hits;
    for (int bar = 0; bar < bars; ++bar) {
        hits.push_back({bar * 4.0, 36, 0.9f});
        for (int b : beats) hits.push_back({bar * 4.0 + (b - 1), 38, 0.9f});
    }
    return hits;
}

/** A song with one drum part (a Drummer track) playing those hits, at 4/4. */
ProjectState songWithDrums(const std::vector<DrumHit>& hits, const std::string& regionId = "drums_1") {
    ProjectState song;
    Track drums; drums.id = "trk_d"; drums.name = "Drums"; drums.type = TrackType::Drummer;
    Region region{regionId, RegionType::Midi, "Drums", 0.0, 64.0, "", {}};
    int i = 0;
    for (const auto& h : hits) {
        MidiNote n; n.id = "n" + std::to_string(i++); n.pitch = h.pitch; n.startBeat = h.beat; n.lengthBeats = 0.25; n.velocity = h.velocity;
        region.midiNotes.push_back(n);
    }
    drums.regions.push_back(region);
    song.tracks.push_back(drums);
    return song;
}

} // namespace

TEST_CASE("The drums say how the song walks, and say 'not known' when they cannot", "[r39][r39_feel]") {
    CHECK(readFromDrums(snareOn({3}, 8), 4).feel == kHalfTime);
    CHECK(readFromDrums(snareOn({2, 4}, 8), 4).feel == kNormal);
    SECTION("these must NOT be guessed") {
        CHECK(readFromDrums(snareOn({1, 2, 3, 4}, 8), 4).feel.empty());   // a snare on every beat says nothing
        CHECK(readFromDrums(snareOn({3}, 2), 4).feel.empty());            // two bars is too little
        CHECK(readFromDrums({}, 4).feel.empty());                          // no drums at all
        CHECK(readFromDrums(snareOn({3}, 8), 3).feel.empty());            // only 4/4 is read so far
        auto mixed = snareOn({3}, 4); for (const auto& h : snareOn({2, 4}, 4)) mixed.push_back({h.beat + 16.0, h.pitch, h.velocity});
        CHECK(readFromDrums(mixed, 4).feel.empty());                       // half the bars each way
    }
    SECTION("ghost notes and fills between the beats do not change the walk") {
        auto hits = snareOn({3}, 8);
        for (int bar = 0; bar < 8; ++bar) {
            hits.push_back({bar * 4.0 + 1.0, 38, 0.3f});    // a soft ghost ON beat 2: too soft to count
            hits.push_back({bar * 4.0 + 2.75, 38, 0.9f});   // a hard hit between beats: not on the beat
        }
        CHECK(readFromDrums(hits, 4).feel == kHalfTime);
    }
    const auto why = readFromDrums(snareOn({1, 2, 3, 4}, 8), 4).why;
    CHECK_FALSE(why.empty());   // "not known" always says why
}

TEST_CASE("A vocal alone never gives a feel; the line says to ask the person", "[r39][r39_feel]") {
    ProjectState song;
    Track vocal; vocal.id = "trk_v"; vocal.type = TrackType::Audio;
    vocal.regions.push_back(Region{"v1", RegionType::Audio, "Vox", 0.0, 100.0, "vox.wav", {}});
    song.tracks.push_back(vocal);
    CHECK(effectiveFeel(song).feel.empty());
    const auto line = feelLine(song);
    CHECK(line.find("not known") != std::string::npos);
    CHECK(line.find("set_song_feel") != std::string::npos);
    CHECK(line.size() < 250);
}

TEST_CASE("The person's word wins, is one Undo, and changes no tempo or note", "[r39][r39_feel]") {
    auto song = songWithDrums(snareOn({3}, 8));
    song.bpm = 132.0;
    const auto notesBefore = song.tracks[0].regions[0].midiNotes.size();
    UndoStack history;
    CHECK(effectiveFeel(song).from == "drums");
    REQUIRE(history.executeCommand(std::make_unique<SetSongFeelCommand>("normal"), song));
    CHECK(effectiveFeel(song).feel == kNormal);
    CHECK(effectiveFeel(song).from == "person");
    CHECK(song.bpm == 132.0);
    CHECK(song.tracks[0].regions[0].midiNotes.size() == notesBefore);
    REQUIRE(history.undo(song));
    CHECK(effectiveFeel(song).feel == kHalfTime);
    CHECK_FALSE(history.executeCommand(std::make_unique<SetSongFeelCommand>("slow"), song));   // refused, not guessed
    CHECK(song.songFeel.empty());
}

TEST_CASE("The person's feel survives save and reopen; an older song's file is unchanged", "[r39][r39_feel]") {
    ProjectState song;
    CHECK(serializeProject(song, 0.0, false).find("song_feel") == std::string::npos);
    song.songFeel = kHalfTime;
    ProjectState reopened;
    REQUIRE(deserializeProject(serializeProject(song, 0.0, false), reopened));
    CHECK(reopened.songFeel == kHalfTime);
    SECTION("a word from a newer Tocco is carried, not dropped, and not used") {
        song.songFeel = "shuffle_feel";
        ProjectState again;
        REQUIRE(deserializeProject(serializeProject(song, 0.0, false), again));
        CHECK(again.songFeel == "shuffle_feel");
        CHECK(effectiveFeel(again).from != "person");
    }
}

TEST_CASE("A new drummer starts in the song's half-time and says why; an existing one is untouched", "[r39][r39_feel]") {
    auto song = songWithDrums(snareOn({3}, 8));
    UndoStack history;
    REQUIRE(history.executeCommand(std::make_unique<AddTrackCommand>("trk_new", "", TrackType::Drummer), song));
    const Track* fresh = findTrack(song, "trk_new");
    REQUIRE(fresh != nullptr);
    CHECK(fresh->drummerStyle == kHalfTime);
    CHECK(history.getLastResultMessage().find("half_time") != std::string::npos);
    CHECK(history.getLastResultMessage().find("If that is wrong") != std::string::npos);
    CHECK(findTrack(song, "trk_d")->drummerStyle == "straight_acoustic");   // the drums that were already there
    SECTION("a normal song keeps the usual first style") {
        auto normal = songWithDrums(snareOn({2, 4}, 8));
        REQUIRE(history.executeCommand(std::make_unique<AddTrackCommand>("trk_n", "", TrackType::Drummer), normal));
        CHECK(findTrack(normal, "trk_n")->drummerStyle == "straight_acoustic");
    }
}

TEST_CASE("The after check: a drum part that walks the other way does not hold", "[r39][r39_feel]") {
    FitInput in;
    in.partIsDrums = true;
    in.partFeel = kNormal; in.partFeelWhy = "the snare lands on beats 2 and 4 in 8 of 8 bars of drums";
    in.songFeel = kHalfTime; in.songFeelFrom = "person"; in.songFeelWhy = "the person said so";
    auto checks = fitChecks(in);
    REQUIRE(checks.size() == 5);
    CHECK(checks[4].verdict == FitVerdict::DoesNotHold);
    CHECK(checks[4].measured.find("set_song_feel") != std::string::npos);
    in.partFeel = kHalfTime;
    CHECK(fitChecks(in)[4].verdict == FitVerdict::Holds);
    in.songFeel.clear(); in.songFeelWhy = "the song has no drum part yet";
    CHECK(fitChecks(in)[4].verdict == FitVerdict::NotMeasured);
    in.partIsDrums = false;
    CHECK(fitChecks(in)[4].verdict == FitVerdict::NotMeasured);
}

TEST_CASE("The after check reads the song without the part it is checking", "[r39][r39_feel]") {
    auto song = songWithDrums(snareOn({2, 4}, 8), "only_drums");
    CHECK(effectiveFeel(song, "only_drums").feel.empty());   // otherwise a part would always agree with itself
    CHECK(partFeel(song, "only_drums").isDrums);
    CHECK(partFeel(song, "only_drums").reading.feel == kNormal);
}
