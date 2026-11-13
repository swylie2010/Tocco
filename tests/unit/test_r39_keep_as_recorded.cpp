/*
 * test_r39_keep_as_recorded.cpp -- the R38 review's open question #6, answered by Sowily (2026-11-12).
 *
 * When a dropped file's name carries a tempo ("loop_128bpm") and the song is at another tempo,
 * Tocco asks "Match my song" or "Keep as recorded". "Keep" played the file at its own speed, but
 * wrote the SONG's tempo down as the file's and marked it [Tempo-locked]: the same lie N41 fixed
 * for vocals with no tempo in the name. A later song tempo change then stretched it.
 *
 * Sowily: "we would assume if it lists a tempo its safe to keep it. but not all files will have
 * that. But certainly if it does, let's go with that." So "Keep as recorded" now plays the file at
 * its own speed, unstretched and unlocked, and says the named tempo; the song's tempo is no longer
 * written down as the file's.
 */
#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>
#include "TestFixtures.h"
#include <state/UndoStack.h>
#include <state/CommandVocabulary.h>
#include <juce_audio_formats/juce_audio_formats.h>

using namespace MusiqueBox;

namespace {

/** Writes one second of silence; the name carries the tempo Tocco reads from it. */
juce::File writeSecondNamed(const juce::String& stem) {
    // WHY a per-run name: a run that crashed must not leave a file the next run mistakes for its own.
    juce::File file = juce::File::getSpecialLocation(juce::File::tempDirectory).getNonexistentChildFile(stem, ".wav");
    juce::AudioBuffer<float> audio(2, 44100);
    audio.clear();
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::AudioFormatWriter> writer(
        wav.createWriterFor(new juce::FileOutputStream(file), 44100, 2, 16, {}, 0));
    REQUIRE(writer != nullptr);
    writer->writeFromAudioSampleBuffer(audio, 0, audio.getNumSamples());
    return file;
}

/** Imports with exactly what the window passes for the person's answer, into a 120 BPM song. */
Region importAnswered(ProjectState& project, UndoStack& stack, bool matchSong, std::string& message) {
    project.bpm = 120.0;
    const juce::File file = writeSecondNamed("tocco_r39_loop_128bpm");
    REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("t", "Loop", TrackType::Audio), project));
    const LoopTempoAnswer answer = loopTempoForAnswer(matchSong, 128.0);
    REQUIRE(stack.executeCommand(std::make_unique<ImportAudioFileCommand>(
        "t", file.getFullPathName().toStdString(), 0.0, "r", answer.fileBpm, answer.policy), project));
    message = stack.getLastResultMessage();
    file.deleteFile();
    return findTrack(project, "t")->regions[0];
}

} // namespace

TEST_CASE("Keep as recorded plays at its own speed and says the named tempo", "[r39]") {
    ProjectState project; UndoStack stack(10);
    std::string message;
    const Region region = importAnswered(project, stack, false, message);
    // The fault this replaces wrote 120 here (the song's) and locked it: this line fails on it. No tempo is stamped:
    // "ignore" with a tempo unlike the song's is misread by the waveform, split and trim (R39 review), so the named
    // tempo is said in words instead.
    CHECK(region.loopOriginalBpm == 0.0);
    CHECK(region.loopBpmPolicy == "ignore");                 // a later song tempo change will not stretch it
    CHECK(region.name.find("[Tempo-locked]") == std::string::npos);
    CHECK(region.name.find("[Auto-tempo]") == std::string::npos);
    CHECK(region.lengthBeats == Catch::Approx(2.0));          // one second at the song's 120: its own speed
    CHECK(message.find("128") != std::string::npos);
    CHECK(message.find("own speed") != std::string::npos);
}

TEST_CASE("Match my song still stretches to the song", "[r39]") {
    ProjectState project; UndoStack stack(10);
    std::string message;
    const Region region = importAnswered(project, stack, true, message);
    CHECK(region.loopOriginalBpm == 128.0);
    CHECK(region.loopBpmPolicy != "ignore");
    CHECK(region.lengthBeats == Catch::Approx(128.0 / 60.0)); // one second of a 128 BPM loop, in beats
}

TEST_CASE("Keep as recorded with no tempo is not invented", "[r39]") {
    const LoopTempoAnswer answer = loopTempoForAnswer(false, 0.0);
    CHECK(answer.fileBpm == 0.0);   // nothing stated: the N41 rule (measure it, play at own speed) applies
}
