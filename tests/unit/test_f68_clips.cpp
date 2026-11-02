/**
 * F68 listening clips -- hidden; run by hand once, the WAVs are evidence, not fixtures.
 *
 * Each clip is 8 bars at 120 bpm (16 s) of two tracks: a plucked generated tone
 * ("vocal": a decaying 440/550/660 Hz note on every beat) and a reverb bus. They let
 * an ear check what the stage tests measure: solo keeps the reverb return, a fade
 * takes its reverb with it, and a frozen track keeps its tail. No personal audio.
 *
 * Cost: hidden (never in the suite); renders three 16 s clips and writes them into
 * the repo's evidence folder. No MainComponent.
 */
#include <catch2/catch_test_macros.hpp>

#include "F68MixFixtures.h"

#include <state/UndoStack.h>

using namespace MusiqueBox;
using namespace MusiqueBox::F68;

namespace {

/** A decaying note on every beat, cycling three pitches -- something a reverb can ring after. */
juce::File writePlucks(const juce::File& root, double seconds) {
    const auto file = root.getChildFile("plucks.wav");
    const int samples = static_cast<int>(seconds * kRate);
    juce::AudioBuffer<float> audio(1, samples);
    const double pitches[] = {440.0, 550.0, 660.0};
    for (int i = 0; i < samples; ++i) {
        const int beat = i / kBeat;
        const double t = static_cast<double>(i % kBeat) / kRate;
        const double hz = pitches[beat % 3];
        audio.setSample(0, i, static_cast<float>(0.4 * std::exp(-t * 9.0) * std::sin(juce::MathConstants<double>::twoPi * hz * t)));
    }
    juce::WavAudioFormat wav;
    auto writer = std::unique_ptr<juce::AudioFormatWriter>(wav.createWriterFor(file.createOutputStream().release(), kRate, 1, 32, {}, 0));
    if (writer) writer->writeFromAudioSampleBuffer(audio, 0, samples);
    return file;
}

InsertEffect bigReverb() {
    InsertEffect reverb;
    reverb.id = "fx_room";
    reverb.type = EffectType::Reverb;
    reverb.parameters = {{"room_size", 0.85f}, {"damping", 0.3f}, {"wet_level", 1.0f}, {"dry_level", 0.0f}, {"width", 1.0f}};
    return reverb;
}

/** The two-track song: plucks for `beats` beats, a post-fader send to a 100%-wet reverb bus. */
ProjectState song(const TempSong& temp, double beats) {
    auto project = emptySong(temp.root);
    auto vocal = toneTrack("vocal", writePlucks(temp.root, beats / 2.0), beats);
    vocal.name = "Vocal";
    vocal.sends.push_back({"room", -6.0f, false, false});
    auto room = busTrack("room");
    room.name = "Room";
    room.inserts.push_back(bigReverb());
    project.tracks = {vocal, room};
    return project;
}

juce::File clipFolder() {
    return juce::File(__FILE__).getParentDirectory().getParentDirectory().getParentDirectory()
        .getChildFile("docs/superpowers/specs/evidence/2026-10-19-f68-listening");
}

void save(const juce::AudioBuffer<float>& audio, const std::string& name) {
    const auto folder = clipFolder();
    folder.createDirectory();
    const auto file = folder.getChildFile(name);
    file.deleteFile();
    juce::WavAudioFormat wav;
    auto writer = std::unique_ptr<juce::AudioFormatWriter>(wav.createWriterFor(file.createOutputStream().release(), kRate, 2, 16, {}, 0));
    REQUIRE(writer);
    REQUIRE(writer->writeFromAudioSampleBuffer(audio, 0, audio.getNumSamples()));
}

} // namespace

TEST_CASE("F68 clips: write the listening clips", "[.f68-clips]") {
    {   // 1. Solo the vocal: its reverb return is still there.
        TempSong temp;
        auto project = song(temp, 32.0);
        project.tracks[0].isSoloed = true;
        save(renderOffline(project, 0.0, 32.0), "1_solo_vocal_keeps_its_reverb.wav");
    }
    {   // 2. Fade the vocal out over bars 5-8: the reverb fades with it (post-fader send).
        TempSong temp;
        auto project = song(temp, 32.0);
        project.tracks[0].automationLanes.push_back({"volume", {{"f1", 0.0, 0.0f, "linear"}, {"f2", 16.0, 0.0f, "linear"}, {"f3", 32.0, -60.0f, "linear"}}});
        save(renderOffline(project, 0.0, 32.0), "2_fade_takes_the_reverb_with_it.wav");
    }
    {   // 3. Freeze a vocal that has its own reverb: 6 bars of notes, then the frozen tail rings out.
        TempSong temp;
        auto project = song(temp, 24.0);
        project.tracks[0].sends.clear();
        auto own = bigReverb();
        own.parameters["wet_level"] = 0.5f;
        own.parameters["dry_level"] = 0.6f;
        project.tracks[0].inserts.push_back(own);
        auto engine = TestFixtures::makeEngine();
        engine->prepareToPlay(kRate, 512);
        UndoStack stack;
        REQUIRE(stack.executeCommand(std::make_unique<FreezeTrackCommand>(*engine, "vocal"), project));
        REQUIRE(project.tracks[0].isFrozen);
        save(renderOffline(project, 0.0, 32.0), "3_frozen_track_keeps_its_tail.wav");
    }
}
