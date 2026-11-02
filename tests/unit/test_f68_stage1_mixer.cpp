/**
 * F68 stage 1 -- Trust the mixer.
 *
 * Every expected value here comes from what a musician is promised, worked out
 * by hand in the comment above it (Rule 25), never from the engine's own
 * arithmetic: "-6.0206 dB is half the amplitude", "hard left means nothing on the
 * right", "solo a track and you hear it AND the reverb it feeds". Each tone has
 * its own frequency so a reading names WHICH sound is in WHICH channel (see
 * F68MixFixtures.h); a test that silence could pass is not a mute test.
 *
 * Cost: renders audio offline and through a live engine (seconds of sound), writes
 * tone WAVs to a private temp folder; no MainComponent. Under 2 s for the file.
 *
 * Levels: every tone file is a 0.5-peak sine. 0.5 at 0 dB, 0.25 at -6.0206 dB,
 * 0.5 * 10^(-12/20) = 0.12559 at -12 dB.
 */
#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>
#include <catch2/generators/catch_generators.hpp>

#include "F68MixFixtures.h"

#include <shadow/ShadowState.h>
#include <state/UndoStack.h>

using namespace MusiqueBox;
using namespace MusiqueBox::F68;
using Catch::Approx;

namespace {

constexpr float kMinus12 = 0.125594f;   // 0.5 * 10^(-12/20) = 0.5 * 0.251189
constexpr int kAt1s = kRate;            // the reading window starts at 1.000 s (beat 2)

AutomationLane flatLane(const std::string& param, float value) {
    AutomationLane lane;
    lane.parameterId = param;
    lane.points = {{"a", 0.0, value}, {"b", 8.0, value}};
    return lane;
}

/** Song with tone tracks "a" (440 Hz) and "b" (1 kHz), 8 beats each. */
ProjectState twoToneSong(const TempSong& song) {
    auto project = emptySong(song.root);
    project.tracks.push_back(toneTrack("a", writeTone(song.root, "a.wav", 440.0, 0.5f, 4.0), 8.0));
    project.tracks.push_back(toneTrack("b", writeTone(song.root, "b.wav", 1000.0, 0.5f, 4.0), 8.0));
    return project;
}

float level(const juce::AudioBuffer<float>& out, int ch, double hz) { return toneLevel(out, ch, hz, kAt1s); }

} // namespace

TEST_CASE("F68 s1: -6.0206 dB on the fader halves the amplitude", "[f68][f68s1][rule25]") {
    TempSong song;
    auto project = twoToneSong(song);
    project.tracks[1].isMuted = true;
    project.tracks[0].volumeDb = -6.0206f;
    const auto out = renderOffline(project, 0.0, 4.0);
    REQUIRE(out.getNumSamples() > 0);
    CHECK(level(out, 0, 440.0) == Approx(0.25f).margin(1.0e-4f));
    CHECK(level(out, 1, 440.0) == Approx(0.25f).margin(1.0e-4f));
}

TEST_CASE("F68 s1: hard left puts nothing on the right, on the master and through a bus", "[f68][f68s1][rule25]") {
    TempSong song;
    auto project = twoToneSong(song);
    project.tracks[1].isMuted = true;
    project.tracks[0].pan = -1.0f;
    SECTION("straight to the master") {}
    SECTION("routed through a bus") {
        project.tracks.push_back(busTrack("bus"));
        project.tracks[0].outputTrackId = "bus";
    }
    const auto out = renderOffline(project, 0.0, 4.0);
    REQUIRE(out.getNumSamples() > 0);
    CHECK(level(out, 0, 440.0) == Approx(0.5f).margin(1.0e-4f));
    CHECK(peakIn(out, 1, 0, out.getNumSamples()) < 1.0e-6f);   // -120 dBFS
}

TEST_CASE("F68 s1: a track routed to a bus keeps its volume automation", "[f68][f68s1][rule25]") {
    TempSong song;
    auto project = twoToneSong(song);
    project.tracks[1].isMuted = true;
    project.tracks.push_back(busTrack("bus"));
    project.tracks[0].outputTrackId = "bus";
    project.tracks[0].automationLanes.push_back(flatLane("volume", -12.0f));
    const auto out = renderOffline(project, 0.0, 4.0);
    REQUIRE(out.getNumSamples() > 0);
    CHECK(level(out, 0, 440.0) == Approx(kMinus12).margin(1.0e-4f));
}

TEST_CASE("F68 s1: a post-fader send follows the fader's automation, a pre-fader send does not", "[f68][f68s1][rule25][plant]") {
    // The only way out of track "a" is the send: its main output goes to a muted bus.
    TempSong song;
    auto project = twoToneSong(song);
    project.tracks[1].isMuted = true;
    project.tracks.push_back(busTrack("returns"));
    auto muted = busTrack("nowhere");
    muted.isMuted = true;
    project.tracks.push_back(muted);
    auto& a = project.tracks[0];
    a.outputTrackId = "nowhere";
    a.automationLanes.push_back(flatLane("volume", -12.0f));
    const bool preFader = GENERATE(false, true);
    a.sends.push_back({"returns", 0.0f, preFader, false});
    const auto out = renderOffline(project, 0.0, 4.0);
    REQUIRE(out.getNumSamples() > 0);
    // Post: the fade the listener hears on the track is the fade on its reverb. Pre: untouched.
    CHECK(level(out, 0, 440.0) == Approx(preFader ? 0.5f : kMinus12).margin(1.0e-4f));
}

TEST_CASE("F68 s1: solo hears the soloed track and every bus it feeds", "[f68][f68s1][rule25]") {
    TempSong song;
    auto project = twoToneSong(song);
    project.tracks.push_back(busTrack("bus"));
    auto& a = project.tracks[0];
    a.isSoloed = true;
    SECTION("through its post-fader send: direct 0.5 plus 0.25 from the -6 dB send") {
        a.sends.push_back({"bus", -6.0206f, false, false});
        const auto out = renderOffline(project, 0.0, 4.0);
        CHECK(level(out, 0, 440.0) == Approx(0.75f).margin(1.0e-4f));
        CHECK(level(out, 0, 1000.0) < 1.0e-5f);
    }
    SECTION("through its output routing") {
        a.outputTrackId = "bus";
        const auto out = renderOffline(project, 0.0, 4.0);
        CHECK(level(out, 0, 440.0) == Approx(0.5f).margin(1.0e-4f));
        CHECK(level(out, 0, 1000.0) < 1.0e-5f);
    }
}

TEST_CASE("F68 s1: a soloed VCA group solos its members", "[f68][f68s1]") {
    TempSong song;
    auto project = twoToneSong(song);
    project.vcaGroups.push_back({0, "Group 1", 0.0f, false, true});
    project.tracks[0].vcaGroup = 0;
    const auto out = renderOffline(project, 0.0, 4.0);
    CHECK(level(out, 0, 440.0) == Approx(0.5f).margin(1.0e-4f));
    CHECK(level(out, 0, 1000.0) < 1.0e-5f);
}

TEST_CASE("F68 s1: mute silences exactly the muted sound", "[f68][f68s1]") {
    TempSong song;
    auto project = twoToneSong(song);
    project.tracks[0].isMuted = true;
    const auto out = renderOffline(project, 0.0, 4.0);
    CHECK(level(out, 0, 440.0) < 1.0e-5f);
    CHECK(level(out, 0, 1000.0) == Approx(0.5f).margin(1.0e-4f));   // the other one is still there
}

TEST_CASE("F68 s1: a VCA group's level adds to automated volume", "[f68][f68s1][rule25]") {
    // Lane -6 dB + group -6.0206 dB = -12.0206 dB -> 0.5 * 10^(-12.0206/20) = 0.5 * 0.250594 = 0.12530
    TempSong song;
    auto project = twoToneSong(song);
    project.tracks[1].isMuted = true;
    project.vcaGroups.push_back({0, "Group 1", -6.0206f, false, false});
    project.tracks[0].vcaGroup = 0;
    project.tracks[0].automationLanes.push_back(flatLane("volume", -6.0f));
    const auto out = renderOffline(project, 0.0, 4.0);
    CHECK(level(out, 0, 440.0) == Approx(0.12530f).margin(1.0e-4f));
}

TEST_CASE("F68 s1: the click is not part of the mix -- the master fader does not turn it down", "[f68][f68s1]") {
    TempSong song;
    auto project = emptySong(song.root);
    project.metronomeEnabled = true;
    auto loud = liveEngine(project);
    project.masterVolumeDb = -40.0f;
    auto quiet = liveEngine(project);
    const auto a = renderLive(*loud, 0.0, kRate);
    const auto b = renderLive(*quiet, 0.0, kRate);
    const float clickAt0 = peakIn(a, 0, 0, kRate);
    REQUIRE(clickAt0 > 0.01f);
    CHECK(peakIn(b, 0, 0, kRate) == Approx(clickAt0).epsilon(0.01));
}

TEST_CASE("F68 s1: the master meter reads the mix, not Dim or Mono", "[f68][f68s1]") {
    // A hard-left 0.5 tone: the mix peaks at 0.5 on the left. Dim (-20 dB) and Mono
    // (left becomes (L+R)/2 = 0.25) change what the speakers get, not the mix.
    TempSong song;
    auto project = twoToneSong(song);
    project.tracks[1].isMuted = true;
    project.tracks[0].pan = -1.0f;
    const bool dim = GENERATE(false, true);
    project.masterDimmed = dim;
    project.masterMono = !dim;
    auto engine = liveEngine(project);
    engine->setMasterDimmed(project.masterDimmed);
    engine->setMasterMono(project.masterMono);
    const auto out = renderLive(*engine, 0.0, 2 * kRate);   // the reading window starts at 1 s
    // The speakers really did get the monitor change...
    CHECK(level(out, 0, 440.0) == Approx(dim ? 0.05f : 0.25f).margin(1.0e-3f));
    // ...and the meter still reads the mix.
    CHECK(engine->getMasterOutputPeakL() == Approx(0.5f).margin(0.02f));
}

TEST_CASE("F68 s1: master volume refuses a value that is not a number", "[f68][f68s1]") {
    ProjectState project;
    auto engine = TestFixtures::makeEngine();
    UndoStack stack;
    REQUIRE(stack.executeCommand(std::make_unique<SetMasterVolumeCommand>(*engine, -3.0f), project));
    CHECK_FALSE(stack.executeCommand(std::make_unique<SetMasterVolumeCommand>(*engine, std::nanf("")), project));
    CHECK(project.masterVolumeDb == -3.0f);
    CHECK(stack.getLastErrorMsg().find("Master volume") != std::string::npos);
}

namespace {

/** Every mixer setting F68 owns, set to a value no default could produce. */
ProjectState fullyMixedSong() {
    ProjectState project;
    project.bpm = 120.0;
    Track a;
    a.id = "a"; a.name = "Lead"; a.type = TrackType::Audio;
    a.volumeDb = -7.5f; a.pan = -0.4f; a.isMuted = false; a.isSoloed = true; a.vcaGroup = 1;
    a.outputTrackId = "bus"; a.automationMode = TrackAutomationMode::Latch;
    a.sends.push_back({"bus", -9.0f, true, false});
    a.automationLanes.push_back({"volume", {{"ap_1", 1.0, -3.0f, "linear"}, {"ap_2", 2.0, -12.0f, "scurve"}}});
    Track bus;
    bus.id = "bus"; bus.name = "Room"; bus.type = TrackType::Bus; bus.volumeDb = -2.0f; bus.isMuted = true;
    project.tracks = {a, bus};
    project.vcaGroups.push_back({1, "Group 2", -4.0f, false, false});
    project.masterVolumeDb = -1.5f; project.masterMuted = false; project.masterDimmed = true; project.masterMono = true;
    project.masterAutomationLanes.push_back({"volume", {{"ap_3", 4.0, -2.0f, "linear"}}});
    project.referenceTrackGainDb = -3.25f; project.referenceTrackActive = true;
    project.nextAutomationPointId = 4;
    return project;
}

juce::File mixFixtureFile() {
    return juce::File(__FILE__).getParentDirectory().getParentDirectory().getChildFile("fixtures/f68/mix_state.tocco");
}

void checkFullyMixed(const ProjectState& p) {
    REQUIRE(p.tracks.size() == 2);
    const auto& a = p.tracks[0];
    CHECK(a.volumeDb == -7.5f); CHECK(a.pan == -0.4f); CHECK(a.isSoloed); CHECK(a.vcaGroup == 1);
    CHECK(a.outputTrackId == "bus"); CHECK(a.automationMode == TrackAutomationMode::Latch);
    REQUIRE(a.sends.size() == 1);
    CHECK(a.sends[0].sendLevelDb == -9.0f); CHECK(a.sends[0].isPreFader);
    REQUIRE(a.automationLanes.size() == 1);
    CHECK(a.automationLanes[0].points[1].curveShape == "scurve");
    CHECK(p.tracks[1].isMuted);
    REQUIRE(p.vcaGroups.size() == 1);
    CHECK(p.vcaGroups[0].volumeDb == -4.0f);
    CHECK(p.masterVolumeDb == -1.5f); CHECK(p.masterDimmed); CHECK(p.masterMono);
    REQUIRE(p.masterAutomationLanes.size() == 1);
    CHECK(p.masterAutomationLanes[0].points[0].value == -2.0f);
    CHECK(p.referenceTrackGainDb == -3.25f); CHECK(p.referenceTrackActive);
}

} // namespace

// Writes the on-disk fixture. Hidden: run by hand once, the file is then committed.
TEST_CASE("F68 s1: write the persisted mix-state fixture", "[.f68-make-fixture]") {
    const auto file = mixFixtureFile();
    file.getParentDirectory().createDirectory();
    REQUIRE(file.replaceWithText(juce::String(serializeProject(fullyMixedSong(), 0.0, false))));
}

TEST_CASE("F68 s1: the persisted mix fixture loads every mixer setting", "[f68][f68s1]") {
    const auto file = mixFixtureFile();
    REQUIRE(file.existsAsFile());
    ProjectState loaded;
    std::string error;
    REQUIRE(deserializeProject(file.loadFileAsString().toStdString(), loaded, &error));
    checkFullyMixed(loaded);
    ProjectState again;   // and it round-trips through the save format unchanged
    REQUIRE(deserializeProject(serializeProject(loaded, 0.0, false), again, &error));
    checkFullyMixed(again);
}

TEST_CASE("F68 s1: every mixer command undoes to exactly the state before it", "[f68][f68s1]") {
    auto project = fullyMixedSong();
    auto engine = TestFixtures::makeEngine();
    UndoStack stack;
    const auto before = serializeProject(project, 0.0, false);
    std::vector<std::unique_ptr<Command>> edits;
    edits.push_back(std::make_unique<SetVolumeCommand>("a", 3.0f));
    edits.push_back(std::make_unique<SetPanCommand>("a", 0.9f));
    edits.push_back(std::make_unique<ToggleMuteCommand>("a"));
    edits.push_back(std::make_unique<ToggleSoloCommand>("a"));
    edits.push_back(std::make_unique<SetMasterVolumeCommand>(*engine, -9.0f));
    edits.push_back(std::make_unique<AddAutomationPointCommand>("master", "volume", 6.0, -8.0f));
    edits.push_back(std::make_unique<SetTrackAutomationModeCommand>("a", "Touch"));
    // Review 1, finding 2: the routing and monitor commands too -- sends, output, VCA, master
    // mute, Dim and Mono -- each set to a value the fixture does not hold.
    edits.push_back(std::make_unique<SetAuxSendCommand>(*engine, "a", "bus", -3.0f));
    edits.push_back(std::make_unique<SetTrackOutputCommand>(*engine, "a", ""));
    edits.push_back(std::make_unique<SetTrackVcaGroupCommand>(*engine, "a", 0));
    edits.push_back(std::make_unique<SetMasterMuteCommand>(*engine, true));
    edits.push_back(std::make_unique<SetMasterDimCommand>(*engine, false));
    edits.push_back(std::make_unique<SetMonitorMonoCommand>(*engine, false));
    for (auto& edit : edits) {
        INFO(edit->getName());
        REQUIRE(stack.executeCommand(std::move(edit), project));
        CHECK(serializeProject(project, 0.0, false) != before);   // the edit really changed the song
        REQUIRE(undoAndSync(stack, project, *engine));           // the app's own Undo route
        CHECK(serializeProject(project, 0.0, false) == before);
    }
}
