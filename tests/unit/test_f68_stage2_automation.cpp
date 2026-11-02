/**
 * F68 stage 2 -- Automation as editable music.
 *
 * Expected values are worked out by hand from the rules in AutomationResolver.h
 * and from musical time (120 bpm: one beat = 0.5 s = 22050 samples), never from
 * the code under test (Rule 25). The rendered envelopes are read PER SAMPLE as
 * gain = output / the known input sine, so "the step lands at 1.000 s" is checked
 * at the sample, not as an average.
 *
 * Cost: renders audio, writes tone WAVs to a private temp folder, and three cases
 * construct a MainComponent (the window's own callbacks and timer). Under 3 s.
 */
#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <map>

#include "F68MixFixtures.h"

#include <shadow/ShadowState.h>
#include <state/AutomationResolver.h>
#include <state/AutomationRules.h>
#include <state/MixReport.h>
#include <state/SectionCommands.h>
#include <state/UndoStack.h>
#include <agent/McpServer.h>
#include <ui/MainComponent.h>

using namespace MusiqueBox;
using namespace MusiqueBox::F68;
using Catch::Approx;

namespace {

constexpr double kHz = 440.0;
constexpr float kAmp = 0.5f;

/** Gain the mix applied at sample n, from the known 0.5-peak 440 Hz source. */
float gainAt(const juce::AudioBuffer<float>& out, int n) {
    // Average over the nearest samples where the source is not near a zero crossing.
    // +-16 samples is a third of a 440 Hz half-cycle, so some of them always qualify.
    float sum = 0.0f;
    int used = 0;
    for (int k = n - 16; k <= n + 16; ++k) {
        const float src = kAmp * static_cast<float>(std::sin(juce::MathConstants<double>::twoPi * kHz * k / kRate));
        if (std::abs(src) < 0.2f) continue;
        sum += out.getSample(0, k) / src;
        ++used;
    }
    return used > 0 ? sum / static_cast<float>(used) : -1.0f;
}

float db(float gainLinear) { return toDb(gainLinear); }

/** The first line where two saved songs differ, or "" when they are the same. */
std::string firstDifference(const std::string& a, const std::string& b) {
    const auto la = juce::StringArray::fromLines(juce::String(a)), lb = juce::StringArray::fromLines(juce::String(b));
    for (int i = 0; i < std::max(la.size(), lb.size()); ++i)
        if (la[i] != lb[i]) return "line " + std::to_string(i + 1) + ": '" + la[i].trim().toStdString() + "' vs '" + lb[i].trim().toStdString() + "'";
    return "";
}

AutomationPoint pt(const std::string& id, double beat, float value, const std::string& curve = "linear") {
    return {id, beat, value, curve};
}

ProjectState oneToneSong(const TempSong& song, double beats = 8.0) {
    auto project = emptySong(song.root);
    project.tracks.push_back(toneTrack("a", writeTone(song.root, "a.wav", kHz, kAmp, beats / 2.0), beats));
    return project;
}

} // namespace

TEST_CASE("F68 s2: the resolver's rules, by hand", "[f68][f68s2][rule25]") {
    // 0 dB at beat 0, a straight line to -12 at beat 4, a step down to -24 at beat 4.
    const std::vector<AutomationPoint> lane = {pt("p1", 0.0, 0.0f), pt("p2", 4.0, -12.0f), pt("p3", 4.0, -24.0f)};
    using automation::Side;
    CHECK(automation::valueAt(lane, -1.0, 5.0f) == Approx(0.0f));     // before the first point
    CHECK(automation::valueAt(lane, 1.0, 5.0f) == Approx(-3.0f));     // a quarter of the way
    CHECK(automation::valueAt(lane, 2.0, 5.0f) == Approx(-6.0f));
    CHECK(automation::valueAt(lane, 4.0, 5.0f, Side::Before) == Approx(-12.0f));   // arriving at the step
    CHECK(automation::valueAt(lane, 4.0, 5.0f) == Approx(-24.0f));    // leaving it
    CHECK(automation::valueAt(lane, 9.0, 5.0f) == Approx(-24.0f));    // after the last point
    const std::vector<AutomationPoint> none;
    CHECK(automation::valueAt(none, 1.0, 5.0f) == Approx(5.0f));      // no points: the static value
    const std::vector<AutomationPoint> curves = {pt("e", 0.0, 0.0f, "exponential"), pt("f", 1.0, 1.0f, "scurve"), pt("g", 2.0, 2.0f)};
    CHECK(automation::valueAt(curves, 0.5, 0.0f) == Approx(0.25f));        // slow start: t^2
    CHECK(automation::valueAt(curves, 1.25, 0.0f) == Approx(1.15625f));    // smoothstep(0.25) = 0.15625
}

TEST_CASE("F68 s2: a stepped gain envelope lands on its sample", "[f68][f68s2][rule25]") {
    // 0 dB until beat 2 (1.000 s = sample 44100), then -12 dB.
    TempSong song;
    auto project = oneToneSong(song);
    project.tracks[0].automationLanes.push_back({"volume", {pt("s1", 0.0, 0.0f), pt("s2", 2.0, 0.0f), pt("s3", 2.0, -12.0f)}});
    const auto out = renderOffline(project, 0.0, 4.0);
    REQUIRE(out.getNumSamples() > 0);
    CHECK(db(gainAt(out, 20000)) == Approx(0.0f).margin(0.05f));     // before
    CHECK(db(gainAt(out, 44090)) == Approx(0.0f).margin(0.05f));     // 10 samples before the step
    CHECK(db(gainAt(out, 44110)) == Approx(-12.0f).margin(0.05f));   // 10 samples after it
    CHECK(db(gainAt(out, 80000)) == Approx(-12.0f).margin(0.05f));   // after
}

TEST_CASE("F68 s2: a ramped gain envelope is where it is drawn", "[f68][f68s2][rule25]") {
    // Flat 0 dB to 1.0 s (beat 2), a straight line to -24 dB at 2.0 s (beat 4), flat after.
    // Halfway (1.5 s) the line is at -12 dB; three quarters (1.75 s) at -18 dB.
    TempSong song;
    auto project = oneToneSong(song);
    project.tracks[0].automationLanes.push_back({"volume", {pt("r1", 0.0, 0.0f), pt("r2", 2.0, 0.0f), pt("r3", 4.0, -24.0f)}});
    const auto out = renderOffline(project, 0.0, 6.0);
    REQUIRE(out.getNumSamples() > 0);
    CHECK(db(gainAt(out, 22050)) == Approx(0.0f).margin(0.05f));
    CHECK(db(gainAt(out, 66150)) == Approx(-12.0f).margin(0.1f));
    CHECK(db(gainAt(out, 77175)) == Approx(-18.0f).margin(0.1f));
    CHECK(db(gainAt(out, 110250)) == Approx(-24.0f).margin(0.1f));
}

TEST_CASE("F68 s2: Touch and Latch play the lane exactly as Read does", "[f68][f68s2]") {
    TempSong song;
    auto project = oneToneSong(song);
    project.tracks[0].automationLanes.push_back({"volume", {pt("s1", 0.0, 0.0f), pt("s2", 2.0, 0.0f), pt("s3", 2.0, -12.0f)}});
    project.tracks[0].automationMode = GENERATE(TrackAutomationMode::Touch, TrackAutomationMode::Latch);
    const auto out = renderOffline(project, 0.0, 4.0);
    CHECK(db(gainAt(out, 80000)) == Approx(-12.0f).margin(0.05f));
}

TEST_CASE("F68 s2: a held fader overrides its lane until it is let go", "[f68][f68s2]") {
    TempSong song;
    auto project = oneToneSong(song);
    project.tracks[0].automationLanes.push_back({"volume", {pt("f1", 0.0, 0.0f), pt("f2", 8.0, 0.0f)}});
    auto engine = liveEngine(project);
    engine->setLiveFaderOverride("a", "volume", -12.0f);
    const auto held = renderLive(*engine, 0.0, kRate);
    CHECK(toneLevel(held, 0, kHz, 30000) == Approx(0.125594f).margin(2.0e-4f));
    engine->clearLiveFaderOverrides();
    const auto released = renderLive(*engine, 0.0, kRate);
    CHECK(toneLevel(released, 0, kHz, 30000) == Approx(0.5f).margin(2.0e-4f));
}

TEST_CASE("F68 s2: the master volume lane uses the same resolver and the same split ramp", "[f68][f68s2][rule25]") {
    TempSong song;
    auto project = oneToneSong(song);
    project.masterAutomationLanes.push_back({"volume", {pt("m1", 0.0, 0.0f), pt("m2", 2.0, 0.0f), pt("m3", 2.0, -12.0f)}});
    const auto out = renderOffline(project, 0.0, 4.0);
    REQUIRE(out.getNumSamples() > 0);
    CHECK(db(gainAt(out, 44090)) == Approx(0.0f).margin(0.05f));
    CHECK(db(gainAt(out, 44110)) == Approx(-12.0f).margin(0.05f));
}

TEST_CASE("F68 s2: a recorded gesture changes only its own span", "[f68][f68s2][rule25]") {
    // Lane: 0 dB at beat 0 to -24 dB at beat 8 (straight line: -3 dB per beat).
    // Gesture holds -20 dB from beat 2 to beat 3. Outside [2, 3] the lane is untouched.
    ProjectState project;
    Track track;
    track.id = "a";
    track.automationLanes.push_back({"volume", {pt("l1", 0.0, 0.0f), pt("l2", 8.0, -24.0f)}});
    project.tracks.push_back(track);
    UndoStack stack;
    REQUIRE(stack.executeCommand(std::make_unique<WriteAutomationGestureCommand>(
        "a", "volume", std::vector<AutomationPoint>{pt("", 2.0, -20.0f), pt("", 3.0, -20.0f)}), project));
    const auto& lane = project.tracks[0].automationLanes[0].points;
    using automation::Side;
    CHECK(automation::valueAt(lane, 1.0, 0.0f) == Approx(-3.0f));
    CHECK(automation::valueAt(lane, 2.0, 0.0f, Side::Before) == Approx(-6.0f));
    CHECK(automation::valueAt(lane, 2.5, 0.0f) == Approx(-20.0f));
    CHECK(automation::valueAt(lane, 3.0, 0.0f) == Approx(-9.0f));
    CHECK(automation::valueAt(lane, 5.0, 0.0f) == Approx(-15.0f));
    stack.undo(project);   // one gesture, one Undo
    CHECK(project.tracks[0].automationLanes[0].points.size() == 2);
}

TEST_CASE("F68 s2: points are refused by name when they break a rule", "[f68][f68s2]") {
    ProjectState project;
    Track track;
    track.id = "a";
    track.automationLanes.push_back({"volume", {pt("x1", 4.0, -6.0f), pt("x2", 4.0, -12.0f)}});
    project.tracks.push_back(track);
    UndoStack stack;
    auto refused = [&](std::unique_ptr<Command> command, const std::string& words) {
        const bool ok = stack.executeCommand(std::move(command), project);
        INFO(stack.getLastErrorMsg());
        return !ok && stack.getLastErrorMsg().find(words) != std::string::npos;
    };
    CHECK(refused(std::make_unique<AddAutomationPointCommand>("a", "volume", 1.0, std::nanf("")), "must be a number"));
    CHECK(refused(std::make_unique<AddAutomationPointCommand>("a", "volume", 1.0, 40.0f), "-100 to 12 dB"));
    CHECK(refused(std::make_unique<AddAutomationPointCommand>("a", "pan", 1.0, 2.0f), "-1 to 1"));
    CHECK(refused(std::make_unique<AddAutomationPointCommand>("a", "volume", -1.0, 0.0f), "beat 0 or later"));
    CHECK(refused(std::make_unique<AddAutomationPointCommand>("a", "volume", 4.0, 0.0f), "at most two points"));
    CHECK(refused(std::make_unique<MoveAutomationPointCommand>("a", "volume", "x1", 4.0, 99.0f), "-100 to 12 dB"));
    CHECK(project.tracks[0].automationLanes[0].points.size() == 2);
}

TEST_CASE("F68 s2: Write is not a mode -- refused by the command, read as Latch from an old song", "[f68][f68s2]") {
    ProjectState project;
    Track track;
    track.id = "a";
    project.tracks.push_back(track);
    UndoStack stack;
    CHECK_FALSE(stack.executeCommand(std::make_unique<SetTrackAutomationModeCommand>("a", "Write"), project));
    CHECK(stack.getLastErrorMsg().find("Read, Touch and Latch") != std::string::npos);
    CHECK(stack.executeCommand(std::make_unique<SetTrackAutomationModeCommand>("a", "Latch"), project));
    CHECK(stringToTrackAutomationMode("Write") == TrackAutomationMode::Latch);
}

TEST_CASE("F68 s2: points paste as one Undo and replace only the span they cover", "[f68][f68s2]") {
    ProjectState project;
    Track track;
    track.id = "a";
    track.automationLanes.push_back({"volume", {pt("k1", 0.0, 0.0f), pt("k2", 8.0, -24.0f)}});
    project.tracks.push_back(track);
    UndoStack stack;
    // Copied shape: -10 at its start, -20 one beat later. Pasted at beat 4.
    const std::vector<AutomationPoint> clip = {pt("", 0.0, -10.0f), pt("", 1.0, -20.0f)};
    REQUIRE(stack.executeCommand(std::make_unique<PasteAutomationPointsCommand>("a", "volume", clip, 4.0), project));
    const auto& lane = project.tracks[0].automationLanes[0].points;
    CHECK(automation::valueAt(lane, 4.5, 0.0f) == Approx(-15.0f));
    CHECK(automation::valueAt(lane, 2.0, 0.0f) == Approx(-6.0f));    // untouched before
    CHECK(automation::valueAt(lane, 6.0, 0.0f) == Approx(-18.0f));   // untouched after
    stack.undo(project);
    CHECK(project.tracks[0].automationLanes[0].points.size() == 2);
}

TEST_CASE("F68 s2: a pasted clip that begins and ends with a step keeps two points per beat, and plays the same", "[f68][f68s2][rule25]") {
    // Review 1, finding 1. The lane already has a step at beat 4 (0 -> -12). The clip is a copy
    // of a recorded ride: it begins with a step (-6 arriving, -3 leaving) and ends with one
    // (-3 arriving, -9 leaving). Pasted at beat 4, its first beat meets the lane's step and the
    // span's own boundary. By hand, what must PLAY: arriving at beat 4, the lane's old value
    // (0 dB, it arrives at the old step); leaving beat 4, the clip's -3; arriving at beat 5,
    // the clip's -3; leaving beat 5, back to the old lane (-12 from beat 4 on).
    ProjectState project;
    Track track;
    track.id = "a";
    track.automationLanes.push_back({"volume", {pt("s1", 0.0, 0.0f), pt("s2", 4.0, 0.0f), pt("s3", 4.0, -12.0f)}});
    project.tracks.push_back(track);
    UndoStack stack;
    const std::vector<AutomationPoint> clip = {pt("", 0.0, -6.0f), pt("", 0.0, -3.0f), pt("", 1.0, -3.0f), pt("", 1.0, -9.0f)};
    REQUIRE(stack.executeCommand(std::make_unique<PasteAutomationPointsCommand>("a", "volume", clip, 4.0), project));
    const auto& lane = project.tracks[0].automationLanes[0].points;
    std::map<double, int> perBeat;
    for (const auto& p : lane) ++perBeat[p.beat];
    for (const auto& [beat, count] : perBeat) { INFO("beat " << beat); CHECK(count <= 2); }
    using automation::Side;
    CHECK(automation::valueAt(lane, 4.0, 99.0f, Side::Before) == Approx(0.0f));
    CHECK(automation::valueAt(lane, 4.0, 99.0f, Side::After) == Approx(-3.0f));
    CHECK(automation::valueAt(lane, 5.0, 99.0f, Side::Before) == Approx(-3.0f));
    CHECK(automation::valueAt(lane, 5.0, 99.0f, Side::After) == Approx(-12.0f));
    CHECK(automation::valueAt(lane, 2.0, 99.0f) == Approx(0.0f));     // untouched before
    CHECK(automation::valueAt(lane, 7.0, 99.0f) == Approx(-12.0f));   // untouched after
}

TEST_CASE("F68 s2: a step plays forwards after load, Undo and a section move, whatever its point ids", "[f68][f68s2][rule25]") {
    // Review 2, finding 1. A step down at beat 4: -6 dB arriving, -12 leaving. Its two points
    // were placed ninth and tenth, so as TEXT their ids sort the wrong way ("ap_10" < "ap_9").
    // By hand: 0 dB at beat 0, a straight line to -6 at beat 4 (so -3 at beat 2), then -12.
    // Sections: A = beats 0-8, B = 8-16. Moving B before A carries A's lane 8 beats later,
    // so the step must then be at beat 12 (-6 arriving, -12 leaving) and -3 at beat 10.
    ProjectState project;
    Track track;
    track.id = "a";
    track.automationLanes.push_back({"volume", {pt("ap_1", 0.0, 0.0f), pt("ap_9", 4.0, -6.0f),
                                                pt("ap_10", 4.0, -12.0f), pt("ap_11", 8.0, -12.0f)}});
    project.tracks.push_back(track);
    project.nextAutomationPointId = 12;
    project.sections = {{"A", "A", 0.0, 8.0}, {"B", "B", 8.0, 8.0}};
    using automation::Side;
    auto stepPlaysForwards = [](const ProjectState& song, double beat) {
        const auto& lane = song.tracks[0].automationLanes[0].points;
        INFO("step at beat " << beat);
        CHECK(automation::valueAt(lane, beat, 99.0f, Side::Before) == Approx(-6.0f));
        CHECK(automation::valueAt(lane, beat, 99.0f, Side::After) == Approx(-12.0f));
        CHECK(automation::valueAt(lane, beat - 2.0, 99.0f) == Approx(-3.0f));
    };
    SECTION("save and load") {
        ProjectState loaded;
        std::string error;
        REQUIRE(deserializeProject(serializeProject(project, 0.0, false), loaded, &error));
        stepPlaysForwards(loaded, 4.0);
    }
    SECTION("Undo of an unrelated edit") {
        UndoStack stack;
        REQUIRE(stack.executeCommand(std::make_unique<SetVolumeCommand>("a", -3.0f), project));
        REQUIRE(stack.undo(project));   // restores the snapshot through the load path
        stepPlaysForwards(project, 4.0);
    }
    SECTION("moving a section") {
        UndoStack stack;
        REQUIRE(stack.executeCommand(std::make_unique<ReorderSectionCommand>("B", "A", CrossingPolicy::KeepWithStart), project));
        stepPlaysForwards(project, 12.0);
    }
}

TEST_CASE("F68 s2: a step exactly on a section boundary stays a step when sections move or copy", "[f68][f68s2][rule25]") {
    // Review 3, finding 1. Section A (beats 0-8) is flat at 0 dB; exactly at its end the lane
    // steps down to -12, and section B (8-16) stays there. Each section keeps its own level:
    // nothing may fade A towards B's -12 (that is what the old pin did -- it gave A's last
    // moment the value LEAVING the step instead of the value arriving at it).
    ProjectState project;
    Track track;
    track.id = "a";
    track.automationLanes.push_back({"volume", {pt("s1", 0.0, 0.0f), pt("s2", 8.0, 0.0f), pt("s3", 8.0, -12.0f)}});
    project.tracks.push_back(track);
    project.nextAutomationPointId = 1;
    project.sections = {{"A", "A", 0.0, 8.0}, {"B", "B", 8.0, 8.0}};
    auto at = [&](double beat) { return automation::valueAt(project.tracks[0].automationLanes[0].points, beat, 99.0f); };
    UndoStack stack;
    SECTION("B moved before A: B's -12 for beats 0-8, then A's flat 0 dB for 8-16") {
        REQUIRE(stack.executeCommand(std::make_unique<ReorderSectionCommand>("B", "A", CrossingPolicy::KeepWithStart), project));
        CHECK(at(2.0) == Approx(-12.0f));
        CHECK(at(7.9) == Approx(-12.0f));
        CHECK(at(8.5) == Approx(0.0f));
        CHECK(at(12.0) == Approx(0.0f));   // the old pin read -6 here: half way down a fade A never had
        CHECK(at(15.9) == Approx(0.0f));
    }
    SECTION("A copied after itself: A, its copy (both flat 0 dB), then B at -12 from beat 16") {
        REQUIRE(stack.executeCommand(std::make_unique<InsertSectionCopyCommand>("A", CrossingPolicy::KeepWithStart), project));
        CHECK(at(4.0) == Approx(0.0f));    // the original A, which did not move (the old pin: -6)
        CHECK(at(7.9) == Approx(0.0f));
        CHECK(at(12.0) == Approx(0.0f));   // the copy
        CHECK(at(15.9) == Approx(0.0f));
        CHECK(at(20.0) == Approx(-12.0f)); // B, now at beats 16-24
    }
}

TEST_CASE("F68 s2: the master lane is reachable by the same commands", "[f68][f68s2]") {
    ProjectState project;
    UndoStack stack;
    REQUIRE(stack.executeCommand(std::make_unique<AddAutomationPointCommand>("master", "volume", 2.0, -6.0f), project));
    REQUIRE(project.masterAutomationLanes.size() == 1);
    CHECK(project.masterAutomationLanes[0].points[0].value == -6.0f);
    stack.undo(project);
    CHECK(project.masterAutomationLanes.empty());
}

TEST_CASE("F68 s2: a tempo change keeps the envelope on its beat", "[f68][f68s2][rule25]") {
    // 120 bpm for beats 0-4 (2.0 s), then 60 bpm: beat 6 is at 2.0 + 2 x 1.0 = 4.0 s = sample 176400.
    TempSong song;
    auto project = oneToneSong(song, 16.0);
    project.tempoMap.events = {{"t0", 0.0, 120.0, TempoCurveType::Step}, {"t1", 4.0, 60.0, TempoCurveType::Step}};
    project.tracks[0].regions[0].loopBpmPolicy = "ignore";   // the tone plays at its own speed
    project.tracks[0].automationLanes.push_back({"volume", {pt("s1", 0.0, 0.0f), pt("s2", 6.0, 0.0f), pt("s3", 6.0, -12.0f)}});
    const auto out = renderOffline(project, 0.0, 8.0);
    REQUIRE(out.getNumSamples() > 176500);
    CHECK(db(gainAt(out, 176390)) == Approx(0.0f).margin(0.05f));
    CHECK(db(gainAt(out, 176410)) == Approx(-12.0f).margin(0.05f));
}

// ---------------------------------------------------------------------------
// Through the real window: the strip's own callbacks, the app's own timer.
// ---------------------------------------------------------------------------

TEST_CASE("F68 s2: one fader ride in Touch is one Undo, and Undo takes all of it back", "[f68][f68s2][gui]") {
    TempSong song;
    auto project = oneToneSong(song);
    project.tracks[0].automationMode = TrackAutomationMode::Touch;
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    UndoStack stack(20);
    auto window = TestFixtures::makeMainComponent(project, engine, stack, {.detachAudioCallback = true, .width = 1280, .height = 720});
    auto& console = window->getMixerPanelForTest()->console();
    // "Before" is the song as a save-and-load reads it back: Undo restores from such a
    // snapshot, and loading gives a hand-built region its default "Take 1".
    ProjectState reread;
    std::string error;
    REQUIRE(deserializeProject(serializeProject(project, 0.0, false), reread, &error));
    const auto before = serializeProject(reread, 0.0, false);
    const auto undosBefore = stack.getUndoSize();

    engine.setPlayheadBeats(1.0);
    engine.setPlaying(true);
    console.onVolumeDragStarted("a", 0.0f);     // grab the fader at beat 1
    engine.setPlayheadBeats(2.0);
    console.onVolumeChanged("a", -6.0f);         // pull it down by beat 2
    engine.setPlayheadBeats(3.0);
    console.onVolumeChanged("a", -6.0f);
    console.onVolumeDragEnded("a", -6.0f);       // let go at beat 3: Touch ends the pass

    CHECK(stack.getUndoSize() == undosBefore + 1);
    REQUIRE(project.tracks[0].automationLanes.size() == 1);
    CHECK(project.tracks[0].volumeDb == 0.0f);   // the ride wrote the lane, not the static fader
    const auto& points = project.tracks[0].automationLanes[0].points;
    CHECK(automation::valueAt(points, 2.5, 99.0f) == Approx(-6.0f));
    CHECK(automation::valueAt(points, 6.0, 99.0f) == Approx(0.0f));   // after the pass: back to the old value

    engine.setPlaying(false);
    REQUIRE(undoAndSync(stack, project, engine));
    CHECK(firstDifference(serializeProject(project, 0.0, false), before) == "");
}

TEST_CASE("F68 s2: the strip and the agent show the same automated volume", "[f68][f68s2][gui][mcp]") {
    TempSong song;
    auto project = oneToneSong(song);
    project.tracks[0].automationLanes.push_back({"volume", {pt("g1", 0.0, 0.0f), pt("g2", 4.0, -12.0f)}});
    project.vcaGroups.push_back({0, "Group 1", -3.0f, false, false});
    project.tracks[0].vcaGroup = 0;
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    UndoStack stack(20);
    auto window = TestFixtures::makeMainComponent(project, engine, stack, {.detachAudioCallback = true, .width = 1280, .height = 720});
    auto* strip = window->getMixerPanelForTest()->console().stripForTest(0);
    REQUIRE(strip != nullptr);
    ShadowStateBuffer shadow;
    McpServer server(project, engine, stack, shadow, true);
    REQUIRE_FALSE(server.getToolDescription("get_mix_values").empty());   // the agent's door exists

    engine.setPlaying(true);
    engine.setPlayheadBeats(3.0);                // the lane is near -9 dB here (3/4 of the way to -12)
    window->timerCallback();
    const double shownAt = engine.getPlayheadBeats();   // the beat the window read (its clock may have moved on)
    engine.setPlaying(false);
    REQUIRE(shownAt == Approx(3.0).margin(0.1));
    const auto agent = mixValuesAt(project, shownAt)["tracks"][0];
    // The fader moves in 0.1 dB steps, so the strip is the agent's value to the nearest step.
    CHECK(strip->faderForTest().getValue() == Approx(static_cast<double>(agent["volume_db"])).margin(0.051));
    CHECK(static_cast<double>(agent["volume_db"]) == Approx(-9.0).margin(0.3));
    CHECK(static_cast<double>(agent["vca_db"]) == Approx(-3.0));
}

TEST_CASE("F68 s2: a Latch ride holds its last value until Stop, or until the cycle jumps back", "[f68][f68s2][gui]") {
    TempSong song;
    auto project = oneToneSong(song);
    project.tracks[0].automationMode = TrackAutomationMode::Latch;
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    UndoStack stack(20);
    auto window = TestFixtures::makeMainComponent(project, engine, stack, {.detachAudioCallback = true, .width = 1280, .height = 720});
    auto& console = window->getMixerPanelForTest()->console();
    const auto undosBefore = stack.getUndoSize();

    engine.setPlayheadBeats(1.0);
    engine.setPlaying(true);
    console.onVolumeDragStarted("a", 0.0f);
    engine.setPlayheadBeats(2.0);
    console.onVolumeChanged("a", -6.0f);
    console.onVolumeDragEnded("a", -6.0f);       // let go at beat 2: Latch keeps writing -6
    CHECK(stack.getUndoSize() == undosBefore);   // nothing committed yet
    engine.setPlayheadBeats(4.0);
    window->timerCallback();                     // still playing: the held value is sampled at beat 4

    SECTION("Stop ends the pass") {
        engine.setPlaying(false);
        window->timerCallback();
    }
    SECTION("the cycle jumping back ends the pass") {
        engine.setPlayheadBeats(0.5);
        window->timerCallback();
        engine.setPlaying(false);
    }
    CHECK(stack.getUndoSize() == undosBefore + 1);   // one pass, one Undo
    REQUIRE(project.tracks[0].automationLanes.size() == 1);
    const auto& points = project.tracks[0].automationLanes[0].points;
    const double ended = points.back().beat;         // where the pass ended (the window's clock may run on)
    CHECK(ended >= 4.0 - 1e-6);
    CHECK(automation::valueAt(points, 3.5, 99.0f) == Approx(-6.0f));         // held after letting go
    CHECK(automation::valueAt(points, ended + 1.0, 99.0f) == Approx(0.0f));  // the old value after Stop
}
