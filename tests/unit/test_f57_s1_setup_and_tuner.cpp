/**
 * F57 stage 1 -- the tuner, the one recording-setup description, and the
 * count-in that agrees with the meter.
 *
 * Expected values come from music, not from the code under test:
 *  - A4 is 440 Hz; E2 is 82.41 Hz; E1 (a bass's open string) is 41.20 Hz;
 *    C6 is 1046.50 Hz. 446 Hz is 1200*log2(446/440) = +23.45 cents above A4.
 *    The spec's bar: A4 within +-3 cents after one declared window.
 *  - A bar of 4/4 is 4 quarter-note beats, 3/4 is 3, 6/8 is 3 (six eighths).
 *    A one-bar count-in is the bar the transport really plays before the start.
 */
#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <engine/AudioEngine.h>
#include <engine/Tuner.h>
#include <state/CommandVocabulary.h>
#include <state/RecordSetup.h>
#include <state/UndoStack.h>
#include <ui/MainComponent.h>
#include <ui/AppMenuBarModel.h>
#include <ui/RecordSetupPanel.h>
#include <cmath>

#include "TestFixtures.h"

using namespace MusiqueBox;
using Catch::Matchers::ContainsSubstring;

namespace {

std::vector<float> sine(double hz, double rate, int count, float level = 0.5f) {
    std::vector<float> x(static_cast<size_t>(count));
    for (int i = 0; i < count; ++i)
        x[static_cast<size_t>(i)] = level * static_cast<float>(std::sin(2.0 * juce::MathConstants<double>::pi * hz * i / rate));
    return x;
}

TunerReading tune(double hz, double rate, double reference = 440.0) {
    const auto x = sine(hz, rate, kTunerWindow);
    return readTuner(x.data(), static_cast<int>(x.size()), rate, reference);
}

double centsBetween(double hz, double targetHz) { return 1200.0 * std::log2(hz / targetHz); }

TimeSignatureEvent meterAt(const std::string& id, double beat, int num, int den) {
    TimeSignatureEvent e;
    e.id = id;
    e.startBeat = beat;
    e.numerator = num;
    e.denominator = den;
    return e;
}

/** 4/4 for four bars (beats 0-16), then 3/4. */
ProjectState fourThenThree() {
    ProjectState p;
    p.timeSignatureMap.events = { meterAt("ts0", 0.0, 4, 4), meterAt("ts1", 16.0, 3, 4) };
    p.countInEnabled = true;
    p.countInBars = 1;
    return p;
}

} // namespace

TEST_CASE("F57 s1: the tuner names A4 within 3 cents at 44.1 and 48 kHz, and other strings too",
          "[f57][f57s1][tuner]") {
    for (double rate : {44100.0, 48000.0}) {
        const auto a4 = tune(440.0, rate);
        REQUIRE(a4.state == TunerReading::State::Pitch);
        CHECK(a4.noteName == "A4");
        CHECK(std::abs(a4.cents) < 3.0);
        CHECK(a4.confidence > 0.9f);
    }
    const auto e2 = tune(82.4069, 44100.0);
    CHECK(e2.noteName == "E2");
    CHECK(std::abs(e2.cents) < 3.0);
    const auto e1 = tune(41.2034, 48000.0);
    CHECK(e1.noteName == "E1");
    CHECK(std::abs(e1.cents) < 3.0);
    const auto c6 = tune(1046.50, 44100.0);
    CHECK(c6.noteName == "C6");
    CHECK(std::abs(c6.cents) < 3.0);
}

TEST_CASE("F57 s1: the tuner says how far off, against the reference it was given",
          "[f57][f57s1][tuner]") {
    const auto sharp = tune(446.0, 44100.0);
    CHECK(sharp.noteName == "A4");
    CHECK(sharp.cents == Catch::Approx(centsBetween(446.0, 440.0)).margin(3.0));
    CHECK_THAT(describeTunerReading(sharp), ContainsSubstring("cents sharp"));
    const auto flat = tune(436.0, 44100.0);
    CHECK(flat.cents == Catch::Approx(centsBetween(436.0, 440.0)).margin(3.0));
    CHECK_THAT(describeTunerReading(flat), ContainsSubstring("cents flat"));
    // An orchestra tuned to A = 432: 432 Hz is A4, in tune.
    const auto baroque = tune(432.0, 44100.0, 432.0);
    CHECK(baroque.noteName == "A4");
    CHECK(std::abs(baroque.cents) < 3.0);
    CHECK(describeTunerReading(baroque) == "In tune: A4");
    // Out-of-range references are held to 400-480, never used raw.
    CHECK(tune(440.0, 44100.0, 1000.0).referenceHz == Catch::Approx(480.0));
}

TEST_CASE("F57 s1: silence reports no pitch, and noise is not given a note",
          "[f57][f57s1][tuner]") {
    std::vector<float> silence(static_cast<size_t>(kTunerWindow), 0.0f);
    const auto quiet = readTuner(silence.data(), kTunerWindow, 44100.0, 440.0);
    CHECK(quiet.state == TunerReading::State::NoSignal);
    CHECK(quiet.noteName.empty());
    CHECK(describeTunerReading(quiet) == "No signal");

    juce::Random random(57);   // fixed seed: the same noise every run
    std::vector<float> noise(static_cast<size_t>(kTunerWindow));
    for (auto& s : noise) s = random.nextFloat() - 0.5f;
    const auto hiss = readTuner(noise.data(), kTunerWindow, 44100.0, 440.0);
    CHECK(hiss.state == TunerReading::State::NoPitch);
    CHECK(describeTunerReading(hiss) == "No clear pitch");
}

TEST_CASE("F57 s1: the engine's tuner tap hears its input after one window, and only when on",
          "[f57][f57s1][tuner]") {
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    engine.prepareToPlay(44100.0, 512);
    const auto tone = sine(440.0, 44100.0, 512 * 24);
    auto feed = [&](int firstBlock, int blocks) {
        juce::AudioBuffer<float> in(2, 512), out(2, 512);
        juce::MidiBuffer midi;
        for (int b = firstBlock; b < firstBlock + blocks; ++b) {
            in.clear();
            in.copyFrom(1, 0, tone.data() + b * 512, 512);   // the tone is on input 2 only
            engine.processBlock(in, out, midi);
        }
    };
    feed(0, 2);
    CHECK(engine.tunerTap().totalWritten() == 0);   // off by default: nothing copied

    engine.setTunerInput(1);
    std::vector<float> window;
    feed(2, 7);   // 3,584 samples: short of one 4,096-sample window
    CHECK_FALSE(engine.tunerTap().readNewest(window, 0));
    feed(9, 2);   // now 4,608
    REQUIRE(engine.tunerTap().readNewest(window, 0));
    const auto reading = readTuner(window.data(), static_cast<int>(window.size()), 44100.0, engine.getTunerReferenceHz());
    CHECK(reading.noteName == "A4");
    CHECK(std::abs(reading.cents) < 3.0);

    engine.setTunerInput(0);   // input 1 is silent
    const uint64_t since = engine.tunerTap().totalWritten();
    feed(11, 8);   // 4,096 fresh samples: exactly one window of input 1
    REQUIRE(engine.tunerTap().readNewest(window, since));
    CHECK(readTuner(window.data(), kTunerWindow, 44100.0, 440.0).state == TunerReading::State::NoSignal);
}

TEST_CASE("F57 s1: one description says device, inputs, monitoring and activity for every recordable track",
          "[f57][f57s1][setup]") {
    ProjectState project;
    Track voice;  voice.id = "v"; voice.name = "Vocals"; voice.type = TrackType::Audio; voice.isArmed = true; voice.inputChannel = 0;
    Track keys;   keys.id = "k";  keys.name = "Keys";   keys.type = TrackType::Audio; keys.inputChannel = 2; keys.inputChannelCount = 2; keys.monitorInput = false;
    Track synth;  synth.id = "s"; synth.name = "Synth"; synth.type = TrackType::Midi; synth.isArmed = true;
    Track bus;    bus.id = "b";   bus.name = "Bus";     bus.type = TrackType::Bus;
    project.tracks = { voice, keys, synth, bus };

    RecordDeviceFacts device;
    device.deviceOpen = true;
    device.inputDeviceName = "Focusrite USB";
    device.outputDeviceName = "Focusrite USB";
    device.inputCount = 3;   // inputs 1-3: the Keys pair (3 + 4) is missing its right side
    device.inputPeaks = { 0.2f, 0.0f, 0.0001f };
    const auto setup = describeRecordSetup(project, device, 0.0);

    REQUIRE(setup.tracks.size() == 3);   // the bus cannot record
    CHECK(setup.tracks[0].inputLabel == "input 1");
    CHECK(setup.tracks[0].activity == "signal");
    CHECK(setup.tracks[0].monitored);
    CHECK(setup.tracks[1].inputLabel == "inputs 3 + 4 (stereo)");
    CHECK(setup.tracks[1].activity == "input missing");
    CHECK_FALSE(setup.tracks[1].monitored);
    CHECK_FALSE(setup.tracks[2].isAudio);
    CHECK(setup.tracks[2].activity.empty());
    CHECK(setup.refusal.empty());
    CHECK(setup.feedbackWarning.empty());   // an interface: no howl to warn about

    project.tracks[1].inputChannelCount = 1;   // Keys on input 3 alone: present, but quiet
    CHECK(describeRecordSetup(project, device, 0.0).tracks[1].activity == "quiet");
}

TEST_CASE("F57 s1: the feedback warning appears only when a built-in mic is monitored through open speakers",
          "[f57][f57s1][setup]") {
    CHECK(routeRisksFeedback("Microphone Array (Realtek(R) Audio)", "Speakers (Realtek(R) Audio)"));
    CHECK_FALSE(routeRisksFeedback("Microphone Array (Realtek(R) Audio)", "Headphones (Realtek(R) Audio)"));
    CHECK_FALSE(routeRisksFeedback("Headset Microphone (Jabra)", "Headset Earphone (Jabra)"));
    CHECK_FALSE(routeRisksFeedback("Line In (Scarlett 2i2)", "Speakers (Scarlett 2i2)"));
    CHECK_FALSE(routeRisksFeedback("", ""));

    ProjectState project;
    Track voice; voice.id = "v"; voice.name = "Vocals"; voice.type = TrackType::Audio; voice.isArmed = true;
    project.tracks = { voice };
    RecordDeviceFacts laptop;
    laptop.deviceOpen = true;
    laptop.inputDeviceName = "Microphone Array (Realtek(R) Audio)";
    laptop.outputDeviceName = "Speakers (Realtek(R) Audio)";
    laptop.inputCount = 2;
    laptop.inputPeaks = { 0.0f, 0.0f };

    const auto warned = describeRecordSetup(project, laptop, 0.0).feedbackWarning;
    CHECK_THAT(warned, ContainsSubstring("Vocals"));
    CHECK_THAT(warned, ContainsSubstring("headphones"));
    project.tracks[0].monitorInput = false;
    CHECK(describeRecordSetup(project, laptop, 0.0).feedbackWarning.empty());   // not heard: cannot howl
    project.tracks[0].monitorInput = true;
    project.tracks[0].isArmed = false;
    CHECK(describeRecordSetup(project, laptop, 0.0).feedbackWarning.empty());   // not armed: input not playing
}

TEST_CASE("F57 s1: the count-in is the bar the transport really plays, in the meter written there",
          "[f57][f57s1][countin]") {
    ProjectState plain;
    plain.countInEnabled = true;
    plain.countInBars = 2;
    CHECK(countInBeatsBefore(plain, 8.0) == Catch::Approx(8.0));   // two bars of the song's 4/4
    plain.countInEnabled = false;
    CHECK(countInBeatsBefore(plain, 8.0) == 0.0);

    auto song = fourThenThree();
    CHECK(countInBeatsBefore(song, 16.0) == Catch::Approx(4.0));   // into bar 5: bar 4 is 4/4
    CHECK(countInBeatsBefore(song, 19.0) == Catch::Approx(3.0));   // into bar 6: bar 5 is 3/4
    song.countInBars = 2;
    CHECK(countInBeatsBefore(song, 19.0) == Catch::Approx(7.0));   // bar 5 (3/4) + bar 4 (4/4)

    ProjectState sixEight;
    sixEight.timeSignatureNumerator = 6;
    sixEight.timeSignatureDenominator = 8;
    sixEight.countInEnabled = true;
    sixEight.countInBars = 1;
    CHECK(countInBeatsBefore(sixEight, 0.0) == Catch::Approx(3.0));   // six eighths = three quarters

    auto described = fourThenThree();
    CHECK_THAT(recordStartPlan(described, 19.0), ContainsSubstring("bar 6, beat 1"));
    CHECK_THAT(recordStartPlan(described, 19.0), ContainsSubstring("1 bar of 3/4"));
}

TEST_CASE("F57 s1: Record rolls back exactly the count-in the setup window announced",
          "[f57][f57s1][countin]") {
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    engine.prepareToPlay(44100.0, 512);
    const juce::File dir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                               .getChildFile("tocco_f57_countin_" + juce::Uuid().toString());
    REQUIRE(dir.createDirectory());
    auto project = fourThenThree();
    project.projectFilePath = dir.getChildFile("song.tocco").getFullPathName().toStdString();
    Track keys; keys.id = "k"; keys.name = "Keys"; keys.type = TrackType::Midi; keys.isArmed = true;
    project.tracks = { keys };
    std::string err;
    REQUIRE(syncEngineTracks(project, engine, &err));

    engine.setPlayheadBeats(19.0);   // bar 6, the second 3/4 bar
    ToggleRecordingCommand record(engine);
    REQUIRE(record.execute(project));
    CHECK(engine.getPlayheadBeats() == Catch::Approx(19.0 - countInBeatsBefore(project, 19.0)));
    CHECK(engine.getPlayheadBeats() == Catch::Approx(16.0));   // before F57: 15, a 4/4 bar under a 3/4 click
    engine.setRecording(false);
    engine.setPlaying(false);
    dir.deleteRecursively();
}

TEST_CASE("F57 s1: K, Shift+K and the Playback menu switch the click and count-in; Musical Typing keeps K as a note",
          "[f57][f57s1][keys]") {
    ProjectState project;
    auto engine = TestFixtures::makeEngine();
    UndoStack undo{20};
    auto ui = TestFixtures::makeMainComponent(project, *engine, undo);

    REQUIRE_FALSE(project.metronomeEnabled);
    CHECK(ui->keyPressed(juce::KeyPress('k')));
    CHECK(project.metronomeEnabled);
    CHECK(ui->keyPressed(juce::KeyPress('K', juce::ModifierKeys::shiftModifier, 'K')));
    CHECK(project.countInEnabled);

    ui->invokeMenuActionForTest(4, AppMenuBarModel::kPlaybackMetronome);
    CHECK_FALSE(project.metronomeEnabled);
    ui->invokeMenuActionForTest(4, AppMenuBarModel::kPlaybackCountIn);
    CHECK_FALSE(project.countInEnabled);

    ui->buttonClicked(&ui->getMusicalTypingButtonForTest());   // Musical Typing on
    ui->keyPressed(juce::KeyPress('k'));
    CHECK_FALSE(project.metronomeEnabled);   // K played a note instead
}

TEST_CASE("F57 s1: the Recording Setup window's switches run the shared commands and its tuner reads the engine",
          "[f57][f57s1][gui]") {
    auto engine = TestFixtures::makeEngine();
    engine->prepareToPlay(44100.0, 512);
    ProjectState project;
    Track voice; voice.id = "v"; voice.name = "Vocals"; voice.type = TrackType::Audio;
    project.tracks = { voice };
    UndoStack undo{20};

    RecordSetupPanel::Callbacks cb;
    cb.describe = [&] { return describeRecordSetup(project, engine->getRecordDeviceFacts(), 0.0); };
    cb.setArmed = [&](const std::string& id, bool on) { undo.executeCommand(std::make_unique<ArmTrackCommand>(id, on), project); };
    cb.setMonitor = [&](const std::string& id, bool on) { undo.executeCommand(std::make_unique<SetTrackMonitorCommand>(id, on), project); };
    cb.setWidth = [&](const std::string& id, int n) { undo.executeCommand(std::make_unique<SetTrackInputWidthCommand>(id, n), project); };
    {
        RecordSetupPanel panel(*engine, cb);
        REQUIRE(panel.getLastSetup().tracks.size() == 1);
        CHECK(engine->getTunerInput() == -1);   // opening the window starts nothing
        CHECK_FALSE(project.tracks[0].isArmed);

        cb.setArmed("v", true);
        cb.setMonitor("v", false);
        panel.refreshNow();
        CHECK(panel.getLastSetup().tracks[0].armed);
        CHECK_FALSE(panel.getLastSetup().tracks[0].monitored);
        REQUIRE(undo.undo(project));
        CHECK(project.tracks[0].monitorInput);   // the window's switch is an ordinary undoable edit

        panel.setTunerChannel(0);
        const auto tone = sine(440.0, 44100.0, 512 * 10);
        juce::AudioBuffer<float> in(1, 512), out(2, 512);
        juce::MidiBuffer midi;
        for (int b = 0; b < 10; ++b) { in.copyFrom(0, 0, tone.data() + b * 512, 512); engine->processBlock(in, out, midi); }
        panel.refreshNow();
        CHECK(panel.getLastTunerReading().noteName == "A4");
        panel.refreshNow();   // nothing new arrived since: say so, do not freeze the old note
        CHECK(panel.tunerAudioStalled());
    }
    CHECK(engine->getTunerInput() == -1);   // closing the window stops the tuner
}
