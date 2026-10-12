/**
 * F57 stage 1 -- the recording input setup: mono or stereo, heard or not.
 *
 * WHAT THIS PROVES, AGAINST THE REAL ENGINE: a track set to a stereo pair writes
 * one two-channel file whose left is input N and whose right is input N+1,
 * sample for sample; two armed audio tracks record at once into their own files;
 * a pair the device cannot supply is refused before any file exists; turning
 * monitoring off silences the input in the output but not in the take; and the
 * raw input meter shows a signal before anything is recorded.
 *
 * Every expected value comes from the test's own signal (a known sine per input
 * channel), not from reading what the engine produced and calling it right.
 * Each case writes only inside its own random temp folder and deletes it.
 */
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <engine/AudioEngine.h>
#include <state/CommandVocabulary.h>
#include <shadow/ShadowState.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <cmath>

#include "TestFixtures.h"

using namespace MusiqueBox;

namespace {

constexpr int kBlock = 512;
constexpr double kRate = 44100.0;

/** The signal on input channel `ch` at absolute sample `n`: a different pitch
    and level per channel, so a swapped or duplicated channel cannot pass. */
float knownInput(int ch, int64_t n) {
    const double hz = 220.0 * (ch + 1);
    const double level = 0.2 + 0.1 * ch;
    return static_cast<float>(level * std::sin(2.0 * juce::MathConstants<double>::pi * hz * n / kRate));
}

/** One block of the known signal on `channels` inputs, starting at `first`. */
juce::AudioBuffer<float> inputBlock(int channels, int64_t first) {
    juce::AudioBuffer<float> buf(channels, kBlock);
    for (int c = 0; c < channels; ++c)
        for (int i = 0; i < kBlock; ++i) buf.setSample(c, i, knownInput(c, first + i));
    return buf;
}

/** A private folder with a saved-song path in it; removed by the destructor. */
struct TempSong {
    juce::File dir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                         .getChildFile("tocco_f57_s1_" + juce::Uuid().toString());
    TempSong() { dir.createDirectory(); dir.getChildFile("song.tocco").replaceWithText("{}"); }
    ~TempSong() { dir.deleteRecursively(); }
    std::string songPath() const { return dir.getChildFile("song.tocco").getFullPathName().toStdString(); }
};

Track audioTrack(const std::string& id, int input, int width) {
    Track t;
    t.id = id;
    t.name = id;
    t.type = TrackType::Audio;
    t.isArmed = true;
    t.inputChannel = input;
    t.inputChannelCount = width;
    return t;
}

/** Feeds `blocks` blocks of the known signal on `channels` inputs. */
void play(AudioEngine& engine, int channels, int blocks) {
    juce::AudioBuffer<float> out(2, kBlock);
    juce::MidiBuffer midi;
    for (int b = 0; b < blocks; ++b) {
        auto in = inputBlock(channels, static_cast<int64_t>(b) * kBlock);
        out.clear();
        engine.processBlock(in, out, midi);
    }
}

std::unique_ptr<juce::AudioFormatReader> openWav(const std::string& path) {
    juce::WavAudioFormat wav;
    return std::unique_ptr<juce::AudioFormatReader>(
        wav.createReaderFor(new juce::FileInputStream(juce::File(path)), true));
}

/** Largest gap between file channel `fileCh` and input channel `inputCh`. */
float worstError(juce::AudioFormatReader& reader, int fileCh, int inputCh) {
    juce::AudioBuffer<float> got(static_cast<int>(reader.numChannels), static_cast<int>(reader.lengthInSamples));
    reader.read(&got, 0, static_cast<int>(reader.lengthInSamples), 0, true, true);
    float worst = 0.0f;
    for (int i = 0; i < got.getNumSamples(); ++i)
        worst = std::max(worst, std::abs(got.getSample(fileCh, i) - knownInput(inputCh, i)));
    return worst;
}

const AudioEngine::RecordedAudioFile* fileFor(const std::vector<AudioEngine::RecordedAudioFile>& files,
                                              const std::string& trackId) {
    for (const auto& f : files) if (f.trackId == trackId) return &f;
    return nullptr;
}

} // namespace

TEST_CASE("F57 s1: a stereo pair and a mono input record at once, each from its own inputs",
          "[f57][f57s1][record]") {
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    engine.prepareToPlay(kRate, kBlock);
    play(engine, 4, 1);  // the engine learns this device has four inputs
    engine.setPlayheadBeats(0.0);

    TempSong song;
    ProjectState project;
    project.projectFilePath = song.songPath();
    project.tracks.push_back(audioTrack("voice", 0, 1));    // mono: input 1
    project.tracks.push_back(audioTrack("keys", 2, 2));     // stereo: inputs 3 + 4
    std::string syncErr;
    REQUIRE(syncEngineTracks(project, engine, &syncErr));

    ToggleRecordingCommand start(engine);
    REQUIRE(start.execute(project));
    play(engine, 4, 8);
    std::vector<AudioEngine::RecordedAudioFile> files;
    engine.stopAudioRecording(files);

    REQUIRE(files.size() == 2);
    auto voiceReader = openWav(fileFor(files, "voice")->filePath);
    auto keysReader = openWav(fileFor(files, "keys")->filePath);
    REQUIRE(voiceReader != nullptr);
    REQUIRE(keysReader != nullptr);
    CHECK(voiceReader->numChannels == 1);
    CHECK(keysReader->numChannels == 2);
    // Eight blocks were played while recording; every frame is kept.
    CHECK(voiceReader->lengthInSamples == 8 * kBlock);
    CHECK(keysReader->lengthInSamples == 8 * kBlock);
    // 16-bit files: one step is 1/32768, so 0.001 is ~30 steps of slack.
    CHECK(worstError(*voiceReader, 0, 0) < 0.001f);
    CHECK(worstError(*keysReader, 0, 2) < 0.001f);   // left = input 3
    CHECK(worstError(*keysReader, 1, 3) < 0.001f);   // right = input 4
}

TEST_CASE("F57 s1: a stereo pair the device cannot supply is refused before any file exists",
          "[f57][f57s1][record]") {
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    engine.prepareToPlay(kRate, kBlock);
    play(engine, 2, 1);  // a two-input device

    TempSong song;
    ProjectState project;
    project.projectFilePath = song.songPath();
    project.tracks.push_back(audioTrack("gtr", 1, 2));  // inputs 2 + 3: there is no 3
    std::string syncErr;
    REQUIRE(syncEngineTracks(project, engine, &syncErr));

    ToggleRecordingCommand start(engine);
    REQUIRE_FALSE(start.execute(project));
    CHECK_THAT(start.getErrorMessage(), Catch::Matchers::ContainsSubstring("stereo pair"));
    CHECK_THAT(start.getErrorMessage(), Catch::Matchers::ContainsSubstring("only 2 input"));
    CHECK_FALSE(engine.isRecording());
    CHECK_FALSE(engine.isPlaying());
    const auto takes = song.dir.getChildFile("recorded_audio").findChildFiles(juce::File::findFiles, false, "*.wav");
    CHECK(takes.isEmpty());
}

TEST_CASE("F57 s1: monitoring off keeps the input out of the speakers, not out of the meter",
          "[f57][f57s1][monitor]") {
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    engine.prepareToPlay(kRate, kBlock);

    ProjectState project;
    project.tracks.push_back(audioTrack("voice", 1, 1));
    juce::AudioBuffer<float> out(2, kBlock);
    juce::MidiBuffer midi;
    auto in = inputBlock(2, 0);

    auto outputPeakWith = [&](bool monitor) {
        project.tracks[0].monitorInput = monitor;
        std::string err;
        REQUIRE(syncEngineTracks(project, engine, &err));
        out.clear();
        engine.processBlock(in, out, midi);
        return std::max(out.getMagnitude(0, 0, kBlock), out.getMagnitude(1, 0, kBlock));
    };

    CHECK(outputPeakWith(true) > 0.2f);      // input 2's sine is level 0.3
    CHECK(outputPeakWith(false) < 1.0e-6f);  // armed, but not heard
    // The raw input meter reads the sound card, so it still shows the singer.
    CHECK(engine.getInputChannelPeak(1) > 0.25f);
    CHECK(engine.getInputChannelPeak(0) > 0.15f);
    CHECK(engine.getInputChannelPeak(2) == 0.0f);   // the device has no third input
    CHECK(engine.getInputChannelPeak(-1) == 0.0f);
}

TEST_CASE("F57 s1: input width and monitoring are undoable audio-track settings",
          "[f57][f57s1][commands]") {
    ProjectState project;
    project.tracks.push_back(audioTrack("voice", 0, 1));
    Track keys;
    keys.id = "keys";
    keys.name = "Keys";
    keys.type = TrackType::Midi;
    project.tracks.push_back(keys);

    SetTrackInputWidthCommand stereo("voice", 2);
    REQUIRE(stereo.execute(project));
    CHECK(project.tracks[0].inputChannelCount == 2);
    REQUIRE(stereo.undo(project));
    CHECK(project.tracks[0].inputChannelCount == 1);

    SetTrackMonitorCommand quiet("voice", false);
    REQUIRE(quiet.execute(project));
    CHECK_FALSE(project.tracks[0].monitorInput);
    REQUIRE(quiet.undo(project));
    CHECK(project.tracks[0].monitorInput);

    SetTrackInputWidthCommand three("voice", 3);
    CHECK_FALSE(three.execute(project));
    CHECK(project.tracks[0].inputChannelCount == 1);

    SetTrackMonitorCommand midiMonitor("keys", false);
    CHECK_FALSE(midiMonitor.execute(project));
    CHECK_THAT(midiMonitor.getErrorMessage(), Catch::Matchers::ContainsSubstring("audio tracks only"));

    SetTrackMonitorCommand missing("nope", true);
    CHECK_FALSE(missing.execute(project));
}

TEST_CASE("F57 s1: songs keep their input width and monitoring; older songs read as mono, monitored",
          "[f57][f57s1][persistence]") {
    ProjectState project;
    Track saved = audioTrack("voice", 2, 2);
    saved.monitorInput = false;
    const juce::var written = serializeTrack(saved, {}, project);
    const Track back = deserializeTrack(written);
    CHECK(back.inputChannelCount == 2);
    CHECK_FALSE(back.monitorInput);

    // A song saved before F57 has neither property.
    juce::var old = serializeTrack(audioTrack("old", 0, 1), {}, project);
    old.getDynamicObject()->removeProperty("input_channel_count");
    old.getDynamicObject()->removeProperty("monitor_input");
    const Track oldBack = deserializeTrack(old);
    CHECK(oldBack.inputChannelCount == 1);
    CHECK(oldBack.monitorInput);

    // A damaged width never asks the writer for channels it cannot have.
    old.getDynamicObject()->setProperty("input_channel_count", 7);
    CHECK(deserializeTrack(old).inputChannelCount == 1);
}
