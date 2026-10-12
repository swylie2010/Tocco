/**
 * F57 stage 1 -- two MIDI tracks, each taking its own part, and Record's
 * save step that keeps the setup.
 *
 * Before F57 the window overwrote every incoming MIDI channel with the device
 * number, so "channel 2 of keyboard 1" could not be told apart from channel 1.
 * These cases send a real channel through the real engine paths -- live play
 * and recording -- and check each armed track hears only its own part.
 */
#include <catch2/catch_test_macros.hpp>
#include <engine/AudioEngine.h>
#include <state/CommandVocabulary.h>
#include <shadow/ShadowState.h>
#include <state/UndoStack.h>
#include <ui/MainComponent.h>
#include <algorithm>

#include "TestFixtures.h"

using namespace MusiqueBox;

namespace {

Track midiTrack(const std::string& id, int device, int channel) {
    Track t;
    t.id = id;
    t.name = id;
    t.type = TrackType::Midi;
    t.isArmed = true;
    t.inputChannel = device;   // for a MIDI track: which device (-1 = all)
    t.midiChannel = channel;   // 0 = any
    return t;
}

void processBlocks(AudioEngine& engine, juce::MidiBuffer& midi, int blocks) {
    juce::AudioBuffer<float> in(2, 512), out(2, 512);
    in.clear();
    for (int b = 0; b < blocks; ++b) {
        out.clear();
        engine.processBlock(in, out, midi);
        midi.clear();
    }
}

} // namespace

TEST_CASE("F57 s1: a MIDI track hears a device and channel only when both match",
          "[f57][f57s1][midi]") {
    CHECK(AudioEngine::midiTrackListens(-1, 0, 3, 9));    // all devices, any channel
    CHECK(AudioEngine::midiTrackListens(0, 2, 0, 2));
    CHECK_FALSE(AudioEngine::midiTrackListens(0, 2, 0, 1));   // right keyboard, wrong channel
    CHECK_FALSE(AudioEngine::midiTrackListens(1, 0, 0, 1));   // wrong keyboard
    CHECK_FALSE(AudioEngine::midiTrackListens(0, 0, -1, 1));  // computer keys go to "all devices" tracks only
}

TEST_CASE("F57 s1: the route table keeps device and channel together for the audio thread",
          "[f57][f57s1][midi]") {
    auto engine = TestFixtures::makeEngine();
    CHECK(engine->routeForMidiSource(-1, 5) == AudioEngine::kComputerKeyboardRoute);
    const int r = engine->routeForMidiSource(0, 2);
    CHECK(r >= 2);
    CHECK(engine->routeForMidiSource(0, 2) == r);       // same pair, same route
    CHECK(engine->routeForMidiSource(0, 3) != r);
    int device = -9, channel = -9;
    engine->midiSourceForRoute(r, device, channel);
    CHECK(device == 0);
    CHECK(channel == 2);
    engine->midiSourceForRoute(AudioEngine::kComputerKeyboardRoute, device, channel);
    CHECK(device == -1);
    CHECK(channel == 1);
}

TEST_CASE("F57 s1: two armed MIDI tracks on one keyboard record only their own channel",
          "[f57][f57s1][midi][record]") {
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    engine.prepareToPlay(44100.0, 512);
    const juce::File dir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                               .getChildFile("tocco_f57_midi_" + juce::Uuid().toString());
    REQUIRE(dir.createDirectory());
    ProjectState project;
    project.projectFilePath = dir.getChildFile("song.tocco").getFullPathName().toStdString();
    project.tracks = { midiTrack("bass", 0, 1), midiTrack("lead", 0, 2) };
    std::string err;
    REQUIRE(syncEngineTracks(project, engine, &err));

    ToggleRecordingCommand record(engine);
    REQUIRE(record.execute(project));
    juce::MidiBuffer none;
    engine.recordIncomingMidiMessage(juce::MidiMessage::noteOn(1, 40, 0.8f), 0);
    engine.recordIncomingMidiMessage(juce::MidiMessage::noteOn(2, 76, 0.8f), 0);
    processBlocks(engine, none, 4);
    engine.recordIncomingMidiMessage(juce::MidiMessage::noteOff(1, 40), 0);
    engine.recordIncomingMidiMessage(juce::MidiMessage::noteOff(2, 76), 0);
    processBlocks(engine, none, 2);
    std::vector<RecordedMidiNote> notes;
    engine.stopMidiRecording(notes);
    engine.setPlaying(false);

    REQUIRE(notes.size() == 2);
    const auto bass = std::find_if(notes.begin(), notes.end(), [](const auto& n) { return n.trackId == "bass"; });
    const auto lead = std::find_if(notes.begin(), notes.end(), [](const auto& n) { return n.trackId == "lead"; });
    REQUIRE(bass != notes.end());
    REQUIRE(lead != notes.end());
    CHECK(bass->pitch == 40);
    CHECK(lead->pitch == 76);
    dir.deleteRecursively();
}

TEST_CASE("F57 s1: live play sends a channel to the track that listens to it, not to its neighbour",
          "[f57][f57s1][midi]") {
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    engine.prepareToPlay(44100.0, 512);
    ProjectState project;
    project.tracks = { midiTrack("bass", 0, 1), midiTrack("lead", 0, 2) };
    std::string err;
    REQUIRE(syncEngineTracks(project, engine, &err));

    // What the window does with "keyboard 1, channel 2, note 76".
    juce::MidiBuffer midi;
    midi.addEvent(juce::MidiMessage::noteOn(engine.routeForMidiSource(0, 2), 76, 0.9f), 0);
    processBlocks(engine, midi, 6);

    const float lead = engine.getTrackInputPeak(engine.getMeterIndexForTrack("lead"));
    const float bass = engine.getTrackInputPeak(engine.getMeterIndexForTrack("bass"));
    CHECK(lead > 0.001f);
    CHECK(bass < 1.0e-6f);
}

TEST_CASE("F57 s1: a track's MIDI channel is an undoable MIDI-track setting that the song keeps",
          "[f57][f57s1][midi][commands]") {
    ProjectState project;
    project.tracks = { midiTrack("keys", -1, 0) };
    Track voice; voice.id = "voice"; voice.name = "Voice"; voice.type = TrackType::Audio;
    project.tracks.push_back(voice);

    SetTrackMidiChannelCommand toTwo("keys", 2);
    REQUIRE(toTwo.execute(project));
    CHECK(project.tracks[0].midiChannel == 2);
    const Track back = deserializeTrack(serializeTrack(project.tracks[0], {}, project));
    CHECK(back.midiChannel == 2);
    REQUIRE(toTwo.undo(project));
    CHECK(project.tracks[0].midiChannel == 0);

    CHECK_FALSE(SetTrackMidiChannelCommand("keys", 17).execute(project));
    CHECK_FALSE(SetTrackMidiChannelCommand("voice", 1).execute(project));

    juce::var old = serializeTrack(project.tracks[0], {}, project);
    old.getDynamicObject()->removeProperty("midi_channel");
    CHECK(deserializeTrack(old).midiChannel == 0);   // a pre-F57 song: any channel
    old.getDynamicObject()->setProperty("midi_channel", 40);
    CHECK(deserializeTrack(old).midiChannel == 0);
}

TEST_CASE("F57 s1: Record on an unsaved song opens Save As and keeps everything set up for the take",
          "[f57][f57s1][save]") {
    ProjectState project;
    auto engine = TestFixtures::makeEngine();
    UndoStack undo{20};
    Track voice; voice.id = "voice"; voice.name = "Voice"; voice.type = TrackType::Audio;
    voice.isArmed = true; voice.inputChannel = 1; voice.inputChannelCount = 2; voice.monitorInput = false;
    project.tracks = { voice };
    auto ui = TestFixtures::makeMainComponent(project, *engine, undo);

    CHECK(ui->keyPressed(juce::KeyPress('r')));
    CHECK(ui->isFileChooserOpenForTest());   // the way forward is offered at once
    CHECK_FALSE(engine->isRecording());
    // Nothing chosen for the take was undone to make room for the save.
    CHECK(project.tracks[0].isArmed);
    CHECK(project.tracks[0].inputChannel == 1);
    CHECK(project.tracks[0].inputChannelCount == 2);
    CHECK_FALSE(project.tracks[0].monitorInput);
}
