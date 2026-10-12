/**
 * F57 stage 2 -- capture and timing, proved with impulses.
 *
 * Every expected position is worked out by hand from the setup, never read back
 * from the code under test:
 *  - at 120 BPM a beat is 0.5 s, so one 4/4 bar is 2 s, one 3/4 bar 1.5 s and
 *    one 6/8 bar (three quarter-note beats) 1.5 s;
 *  - a click heard at output sample n and played back by a singer arrives at
 *    input sample n + (input latency + output latency), so a take moves EARLIER
 *    by that many samples -- and by the calibrated manual offset, once.
 * The file positions are exact (offline: the writer's gate is sample-accurate).
 * Live MIDI arrives between blocks, so its bound is one output block, stated
 * as such -- this is digital timing, not a hardware round-trip measurement.
 */
#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <engine/AudioEngine.h>
#include <state/CommandVocabulary.h>
#include <state/TakePlacement.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <cmath>

#include "TestFixtures.h"

using namespace MusiqueBox;
using Catch::Approx;

namespace {

/** A song saved in its own temp folder, one armed audio track on input 1. */
struct Rig {
    juce::File dir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                         .getChildFile("tocco_f57_s2_" + juce::Uuid().toString());
    std::unique_ptr<AudioEngine> engine = TestFixtures::makeEngine();
    ProjectState project;
    double rate;
    int block;

    Rig(double sampleRate, int blockSize) : rate(sampleRate), block(blockSize) {
        dir.createDirectory();
        project.projectFilePath = dir.getChildFile("song.tocco").getFullPathName().toStdString();
        Track t;
        t.id = "voice"; t.name = "Voice"; t.type = TrackType::Audio; t.isArmed = true; t.inputChannel = 0;
        project.tracks.push_back(t);
        engine->prepareToPlay(rate, block);
        std::string err;
        syncEngineTracks(project, *engine, &err);
    }
    ~Rig() { engine->setRecording(false); engine->setPlaying(false); dir.deleteRecursively(); }

    /** Plays `samples` of input, a single full-scale impulse at each listed
        input sample (counted from the first sample after Record). */
    void play(int64_t samples, std::vector<int64_t> impulses) {
        juce::AudioBuffer<float> in(1, block), out(2, block);
        juce::MidiBuffer midi;
        for (int64_t at = 0; at < samples; at += block) {
            in.clear();
            for (auto i : impulses) if (i >= at && i < at + block) in.setSample(0, static_cast<int>(i - at), 1.0f);
            engine->processBlock(in, out, midi);
            // The take reaches disk through a ~0.75 s buffer that a background
            // thread drains in real time. Pumping blocks with no pause outruns it
            // (the first run of this test lost everything after 0.73 s), so give
            // the writer a moment every few blocks -- still ~10x faster than real time.
            if ((at / block) % 4 == 3) juce::Thread::sleep(2);
        }
    }

    std::vector<AudioEngine::RecordedAudioFile> stop() {
        // A take that lost blocks must fail here, not pass with a hole in it.
        CHECK(engine->getDropoutCount() == 0);
        std::vector<AudioEngine::RecordedAudioFile> files;
        engine->stopAudioRecording(files);
        engine->setPlaying(false);
        return files;
    }
};

/** Every frame of the take whose magnitude is over half scale. */
std::vector<int64_t> impulseFrames(const std::string& path, int64_t* lengthOut = nullptr) {
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::AudioFormatReader> reader(wav.createReaderFor(new juce::FileInputStream(juce::File(path)), true));
    std::vector<int64_t> found;
    if (reader == nullptr) return found;
    if (lengthOut) *lengthOut = reader->lengthInSamples;
    juce::AudioBuffer<float> buf(1, static_cast<int>(reader->lengthInSamples));
    reader->read(&buf, 0, buf.getNumSamples(), 0, true, false);
    for (int i = 0; i < buf.getNumSamples(); ++i) if (std::abs(buf.getSample(0, i)) > 0.5f) found.push_back(i);
    return found;
}

/** Where on the timeline file frame `frame` of the committed region plays, at 120 BPM. */
double timelineBeatOf(const Region& r, int64_t frame, double rate) {
    const double clipSeconds = r.clipStartBeat * 60.0 / r.loopOriginalBpm;
    return r.startBeat + (static_cast<double>(frame) / rate - clipSeconds) * 2.0;
}

const Region& onlyRegion(const ProjectState& p) {
    REQUIRE(p.tracks[0].regions.size() == 1);
    return p.tracks[0].regions[0];
}

} // namespace

TEST_CASE("F57 s2: a take moves earlier by its latency through the tempo map, and trims rather than clamps at beat 0",
          "[f57][f57s2][placement]") {
    ProjectState song;   // 120 BPM: 1 s = 2 beats
    auto later = placeRecordedTake(song, 8.0, 10.0, 0.02);
    CHECK(later.startBeat == Approx(8.0 - 0.04));
    CHECK(later.clipStartBeat == 0.0);
    CHECK(later.lengthBeats == Approx(20.0));

    auto top = placeRecordedTake(song, 0.0, 10.0, 0.02);
    CHECK(top.startBeat == 0.0);
    CHECK(top.trimmedSeconds == Approx(0.02));
    CHECK(top.clipStartBeat == Approx(0.04));          // 0.02 s of file skipped
    CHECK(top.lengthBeats == Approx((10.0 - 0.02) * 2.0));

    auto early = placeRecordedTake(song, 4.0, 1.0, -0.01);   // calibrated: this rig records EARLY
    CHECK(early.startBeat == Approx(4.02));

    // 120 BPM until beat 8, then 60 BPM: four seconds from beat 8 are four beats,
    // not the eight the song's one BPM would claim.
    TempoEvent slow; slow.id = "t1"; slow.startBeat = 8.0; slow.bpm = 60.0;
    song.tempoMap.events.push_back(slow);
    auto mapped = placeRecordedTake(song, 8.0, 4.0, 0.0);
    CHECK(mapped.lengthBeats == Approx(4.0));
}

TEST_CASE("F57 s2: an impulse lands on its beat at 44.1 and 48 kHz, every block size, from beat 0 and from bar 3",
          "[f57][f57s2][timing]") {
    for (double rate : {44100.0, 48000.0}) {
        for (int block : {64, 256, 480, 512, 1024}) {
            for (double start : {0.0, 8.0}) {
                CAPTURE(rate, block, start);
                Rig rig(rate, block);
                rig.engine->setDeviceLatency(96, 160);     // 256 samples round trip
                rig.engine->setManualLatencyOffsetMs(0.0);
                rig.engine->setPlayheadBeats(start);
                ToggleRecordingCommand record(*rig.engine);
                REQUIRE(record.execute(rig.project));
                const int64_t impulseAt = static_cast<int64_t>(rate);   // one second in
                rig.play(static_cast<int64_t>(rate * 1.5), {impulseAt});
                auto files = rig.stop();
                REQUIRE(files.size() == 1);
                int64_t length = 0;
                const auto found = impulseFrames(files[0].filePath, &length);
                REQUIRE(found.size() == 1);
                CHECK(found[0] == impulseAt);                         // exact in the file
                CHECK(files[0].durationSeconds == Approx(length / rate)); // Stop reports what was kept

                CommitRecordingCommand commit({}, files, rig.engine.get());
                REQUIRE(commit.execute(rig.project));
                // Played against the click 256 samples before it arrived.
                const double expectedBeat = start + (impulseAt - 256) / rate * 2.0;
                CHECK(timelineBeatOf(onlyRegion(rig.project), found[0], rate) == Approx(expectedBeat).margin(0.5 / rate));
            }
        }
    }
}

TEST_CASE("F57 s2: the calibrated manual offset moves a take once, not twice",
          "[f57][f57s2][timing]") {
    Rig rig(48000.0, 480);
    rig.engine->setDeviceLatency(0, 0);
    rig.engine->setManualLatencyOffsetMs(10.0);    // 480 samples at 48 kHz
    rig.engine->setPlayheadBeats(8.0);
    ToggleRecordingCommand record(*rig.engine);
    REQUIRE(record.execute(rig.project));
    rig.play(48000, {24000});
    auto files = rig.stop();
    REQUIRE(files.size() == 1);
    CHECK(files[0].startBeat == Approx(8.0));      // the engine leaves the manual offset to the commit
    CommitRecordingCommand commit({}, files, rig.engine.get());
    REQUIRE(commit.execute(rig.project));
    CHECK(onlyRegion(rig.project).startBeat == Approx(8.0 - 0.010 * 2.0));   // 10 ms = 0.02 beats, once
}

TEST_CASE("F57 s2: the count-in's clicks are not in the take; the take starts at the record point in 4/4, 3/4 and 6/8",
          "[f57][f57s2][countin]") {
    struct Meter { int num, den; double barSeconds; };
    for (const Meter m : {Meter{4, 4, 2.0}, Meter{3, 4, 1.5}, Meter{6, 8, 1.5}}) {
        CAPTURE(m.num, m.den);
        Rig rig(44100.0, 512);
        rig.project.timeSignatureNumerator = m.num;
        rig.project.timeSignatureDenominator = m.den;
        rig.project.countInEnabled = true;
        rig.project.countInBars = 1;
        rig.engine->setDeviceLatency(0, 0);
        rig.engine->setPlayheadBeats(8.0);
        ToggleRecordingCommand record(*rig.engine);
        REQUIRE(record.execute(rig.project));
        CHECK(rig.engine->getPlayheadBeats() == Approx(8.0 - m.barSeconds * 2.0));
        const int64_t duringCountIn = static_cast<int64_t>(44100.0 * m.barSeconds * 0.5);
        const int64_t afterIt = static_cast<int64_t>(44100.0 * (m.barSeconds + 0.25));
        rig.play(static_cast<int64_t>(44100.0 * (m.barSeconds + 1.0)), {duringCountIn, afterIt});
        auto files = rig.stop();
        REQUIRE(files.size() == 1);
        const auto found = impulseFrames(files[0].filePath);
        REQUIRE(found.size() == 1);                                  // the count-in impulse was not captured
        CHECK(found[0] == afterIt - static_cast<int64_t>(44100.0 * m.barSeconds));   // file frame 0 = the record point
        CHECK(files[0].startBeat == Approx(8.0));
    }
}

TEST_CASE("F57 s2: a MIDI note and an audio impulse played together land within one output block",
          "[f57][f57s2][midi]") {
    for (int block : {64, 512}) {
        CAPTURE(block);
        Rig rig(44100.0, block);
        Track keys; keys.id = "keys"; keys.name = "Keys"; keys.type = TrackType::Midi; keys.isArmed = true;
        rig.project.tracks.push_back(keys);
        std::string err;
        REQUIRE(syncEngineTracks(rig.project, *rig.engine, &err));
        rig.engine->setDeviceLatency(0, 0);
        rig.engine->setPlayheadBeats(0.0);
        ToggleRecordingCommand record(*rig.engine);
        REQUIRE(record.execute(rig.project));
        const int blocksBefore = 40;
        rig.play(static_cast<int64_t>(blocksBefore) * block, {});
        // The key and the microphone hear the same moment: the start of the next block.
        rig.engine->recordIncomingMidiMessage(juce::MidiMessage::noteOn(1, 60, 0.8f), -1);
        rig.play(static_cast<int64_t>(block) * 4, {0});
        rig.engine->recordIncomingMidiMessage(juce::MidiMessage::noteOff(1, 60), -1);
        rig.play(block, {});
        std::vector<RecordedMidiNote> notes;
        rig.engine->stopMidiRecording(notes);
        auto files = rig.stop();
        REQUIRE(notes.size() == 1);
        REQUIRE(files.size() == 1);
        const auto found = impulseFrames(files[0].filePath);
        REQUIRE(found.size() == 1);
        const double audioBeat = files[0].startBeat + found[0] / 44100.0 * 2.0;
        CHECK(std::abs(notes[0].startBeat - audioBeat) <= block / 44100.0 * 2.0 + 1e-9);
    }
}

TEST_CASE("F57 s2: Stop completes a take once, and a silent take is kept with a sentence saying so",
          "[f57][f57s2][stop]") {
    Rig rig(44100.0, 512);
    rig.engine->setPlayheadBeats(0.0);
    ToggleRecordingCommand record(*rig.engine);
    REQUIRE(record.execute(rig.project));
    rig.play(44100, {});                                  // nothing plugged in: silence
    auto files = rig.stop();
    REQUIRE(files.size() == 1);
    CHECK(files[0].peak == 0.0f);
    CHECK(files[0].durationSeconds == Approx(44544.0 / 44100.0));   // 87 whole blocks of 512 were kept
    std::vector<AudioEngine::RecordedAudioFile> again;
    rig.engine->stopAudioRecording(again);
    CHECK(again.empty());                                 // a second Stop finds nothing left to complete

    CommitRecordingCommand commit({}, files, rig.engine.get());
    REQUIRE(commit.execute(rig.project));                 // silence is a valid recording
    CHECK(onlyRegion(rig.project).fileReference.size() > 0);
    CHECK_THAT(commit.getResultMessage(), Catch::Matchers::ContainsSubstring("silent"));
    CHECK_THAT(commit.getResultMessage(), Catch::Matchers::ContainsSubstring("input 1"));
}
