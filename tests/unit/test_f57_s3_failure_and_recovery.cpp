/**
 * F57 stage 3 -- failure and recovery: a take that the disk, the device or a
 * crash cut short is kept as far as it got, is never called complete, and a
 * take left recording by a crash can be put back without touching the original.
 *
 * Expected numbers are worked out from the setup, never read back from the code
 * under test: at 44.1 kHz a second is 44,100 frames; at 120 BPM a second is two
 * beats; a 16-bit mono frame is 2 bytes.
 *
 * Faults are injected where the real ones arrive: the disk through the same
 * write call a full disk refuses (ScopedRecordDiskLimit), the device through the
 * same releaseResources() JUCE calls when a device stops, a lost input by
 * handing the engine fewer input channels, a crash by leaving a take file with
 * the header a crash leaves (length 0) beside its recovery marker.
 */
#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <engine/AudioEngine.h>
#include <engine/RecordFileWriter.h>
#include <state/CommandVocabulary.h>
#include <state/TakeRecovery.h>
#include <juce_audio_formats/juce_audio_formats.h>

#include "TestFixtures.h"

using namespace MusiqueBox;
using Catch::Approx;
using Catch::Matchers::ContainsSubstring;

namespace {

constexpr double kRate = 44100.0;
constexpr int kBlock = 512;

/** A song saved in its own temp folder, one armed mono audio track. */
struct Rig {
    juce::File dir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                         .getChildFile("tocco_f57_s3_" + juce::Uuid().toString());
    std::unique_ptr<AudioEngine> engine = TestFixtures::makeEngine();
    ProjectState project;

    explicit Rig(int inputChannel = 0) {
        dir.createDirectory();
        project.projectFilePath = dir.getChildFile("song.tocco").getFullPathName().toStdString();
        Track t;
        t.id = "voice"; t.name = "Voice"; t.type = TrackType::Audio; t.isArmed = true; t.inputChannel = inputChannel;
        project.tracks.push_back(t);
        engine->prepareToPlay(kRate, kBlock);
        engine->setDeviceLatency(0, 0);
        engine->setManualLatencyOffsetMs(0.0);
        std::string err;
        syncEngineTracks(project, *engine, &err);
    }
    ~Rig() { engine->setRecording(false); engine->setPlaying(false); dir.deleteRecursively(); }

    juce::File recordedDir() const { return dir.getChildFile("recorded_audio"); }

    void record() {
        ToggleRecordingCommand cmd(*engine);
        REQUIRE(cmd.execute(project));
    }

    /** `frames` of a steady 0.25 signal on `inputs` input channels, paced so
        the background writer keeps up (see the F57 s2 rig). */
    void play(int64_t frames, int inputs = 1) {
        juce::AudioBuffer<float> in(inputs, kBlock), out(2, kBlock);
        juce::MidiBuffer midi;
        for (int64_t at = 0; at < frames; at += kBlock) {
            for (int c = 0; c < inputs; ++c) juce::FloatVectorOperations::fill(in.getWritePointer(c), 0.25f, kBlock);
            engine->processBlock(in, out, midi);
            if ((at / kBlock) % 4 == 3) juce::Thread::sleep(2);
        }
    }

    std::vector<AudioEngine::RecordedAudioFile> stop() {
        std::vector<AudioEngine::RecordedAudioFile> files;
        engine->stopAudioRecording(files);
        engine->setPlaying(false);
        return files;
    }
};

int64_t framesReadable(const juce::File& f) {
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::AudioFormatReader> reader(wav.createReaderFor(new juce::FileInputStream(f), true));
    return reader ? reader->lengthInSamples : -1;
}

/** A 16-bit mono WAV of `frames` frames at kRate, every sample `value`. */
void writeWav(const juce::File& f, int frames, float value) {
    f.deleteFile();
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::AudioFormatWriter> w(wav.createWriterFor(new juce::FileOutputStream(f), kRate, 1, 16, {}, 0));
    REQUIRE(w != nullptr);
    juce::AudioBuffer<float> buf(1, frames);
    buf.clear();
    for (int i = 0; i < frames; ++i) buf.setSample(0, i, value);
    if (frames > 0) REQUIRE(w->writeFromAudioSampleBuffer(buf, 0, frames));
}

/** Makes `f` look exactly like a take Tocco was writing when it crashed: the
    header still claims the 0 frames it claimed when recording began. */
void leaveHeaderAsAtStart(const juce::File& f) {
    const WavLayout l = scanWav(f);
    REQUIRE(l.ok);
    juce::FileOutputStream out(f);
    REQUIRE(out.setPosition(l.dataOffset - 4));
    out.writeInt(0);
}

juce::MemoryBlock bytesOf(const juce::File& f) {
    juce::MemoryBlock mb;
    f.loadFileAsData(mb);
    return mb;
}

} // namespace

TEST_CASE("F57 s3: the repair reads what is on disk, not what the header claims, and never changes the original",
          "[f57][f57s3][wavrepair]") {
    Rig rig;
    const juce::File dir = rig.dir;
    const juce::File take = dir.getChildFile("take.wav");
    writeWav(take, 1000, 0.5f);
    leaveHeaderAsAtStart(take);
    { juce::FileOutputStream tail(take); tail.writeByte(7); }   // half a frame the crash cut off
    const auto before = bytesOf(take);

    const WavLayout l = scanWav(take);
    REQUIRE(l.ok);
    CHECK(l.headerFrames() == 0);
    CHECK(l.framesOnDisk == 1000);                 // 2001 bytes of sound = 1000 whole 2-byte frames
    CHECK(framesReadable(take) == 0);              // why nothing could read it before

    const juce::File copy = dir.getChildFile("take_recovered.wav");
    int64_t frames = 0;
    CHECK(writeRepairedCopy(take, copy, &frames).empty());
    CHECK(frames == 1000);
    CHECK(framesReadable(copy) == 1000);
    CHECK(bytesOf(take) == before);                // the original is untouched
    CHECK_THAT(writeRepairedCopy(take, copy), ContainsSubstring("never overwritten"));

    // In place, the header is brought DOWN to what the disk holds, never up.
    const juce::File claimsTooMuch = dir.getChildFile("full.wav");
    writeWav(claimsTooMuch, 1000, 0.5f);
    claimsTooMuch.getSiblingFile("cut.wav").deleteFile();
    REQUIRE(claimsTooMuch.copyFileTo(claimsTooMuch.getSiblingFile("cut.wav")));
    const juce::File cut = claimsTooMuch.getSiblingFile("cut.wav");
    { const auto all = bytesOf(cut); cut.replaceWithData(all.getData(), all.getSize() - 400); }   // 200 frames lost
    CHECK(reconcileWavHeaderInPlace(cut, &frames).empty());
    CHECK(frames == 800);
    CHECK(framesReadable(cut) == 800);
    CHECK(scanWav(juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("no_such.wav")).ok == false);
}

TEST_CASE("F57 s3: a disk that fills mid-take keeps every frame that reached it and says the take was cut short",
          "[f57][f57s3][disk]") {
    Rig rig;
    rig.engine->setPlayheadBeats(0.0);
    rig.record();
    std::vector<AudioEngine::RecordedAudioFile> files;
    {
        ScopedRecordDiskLimit diskFullAfter(22050);   // half a second
        rig.play(static_cast<int64_t>(kRate * 1.5));
        files = rig.stop();
    }
    CHECK(rig.engine->getDropoutCount() == 0);       // a full disk is not reported as dropouts every block
    REQUIRE(files.size() == 1);
    CHECK(files[0].durationSeconds == Approx(0.5));
    CHECK(framesReadable(juce::File(files[0].filePath)) == 22050);
    CHECK_THAT(files[0].interruption, ContainsSubstring("disk stopped accepting the recording at 0:00"));
    CHECK_THAT(files[0].interruption, ContainsSubstring("disk full"));

    CommitRecordingCommand commit({}, files, rig.engine.get());
    REQUIRE(commit.execute(rig.project));
    CHECK(rig.project.tracks[0].regions.size() == 1);
    CHECK_THAT(commit.getResultMessage(), ContainsSubstring("Voice: this take was cut short"));
    CHECK(CommitRecordingCommand::messageNeedsAttention(commit.getResultMessage()));
    CHECK_FALSE(markerFileFor(juce::File(files[0].filePath)).exists());   // finished, so not "still recording"
}

TEST_CASE("F57 s3: a disk that refuses the first frame keeps nothing and the commit fails with the reason",
          "[f57][f57s3][disk]") {
    Rig rig;
    rig.engine->setPlayheadBeats(0.0);
    rig.record();
    std::vector<AudioEngine::RecordedAudioFile> files;
    {
        ScopedRecordDiskLimit diskFull(0);
        rig.play(static_cast<int64_t>(kRate * 0.5));
        files = rig.stop();
    }
    CHECK(files.empty());
    REQUIRE(rig.engine->takeLossesFromLastStop().size() == 1);
    CHECK(CommitRecordingCommand::hasSomethingToReport({}, files, *rig.engine));   // callers used to say nothing here
    CommitRecordingCommand commit({}, files, rig.engine.get());
    CHECK_FALSE(commit.execute(rig.project));
    CHECK_THAT(commit.getErrorMessage(), ContainsSubstring("Voice: nothing from this take was added"));
    CHECK_THAT(commit.getErrorMessage(), ContainsSubstring("nothing reached the disk"));
    CHECK(rig.project.tracks[0].regions.empty());
}

TEST_CASE("F57 s3: a device that stops mid-take ends the take there, even if it comes back",
          "[f57][f57s3][device]") {
    Rig rig;
    rig.engine->setPlayheadBeats(0.0);
    rig.record();
    rig.play(static_cast<int64_t>(kRate));          // one second (87 blocks of 512 = 44,544 frames)
    rig.engine->releaseResources();                 // what JUCE calls when the device stops
    CHECK_FALSE(rig.engine->isRecording());
    rig.engine->prepareToPlay(kRate, kBlock);       // the device comes back...
    rig.play(static_cast<int64_t>(kRate));          // ...and plays on: none of this may join the take
    CHECK(rig.engine->popTakeCutByDevice());
    CHECK_FALSE(rig.engine->popTakeCutByDevice());  // once
    auto files = rig.stop();
    REQUIRE(files.size() == 1);
    CHECK(framesReadable(juce::File(files[0].filePath)) == 44544);
    CHECK_THAT(files[0].interruption, ContainsSubstring("the audio device stopped at 0:01"));
    CommitRecordingCommand commit({}, files, rig.engine.get());
    REQUIRE(commit.execute(rig.project));
    CHECK_THAT(commit.getResultMessage(), ContainsSubstring("cut short -- the audio device stopped"));
}

TEST_CASE("F57 s3: an input that disappears mid-take keeps the timing as silence and is named at Stop",
          "[f57][f57s3][input]") {
    Rig rig(1);                                     // records input 2
    rig.play(kBlock, 2);                            // the device the take starts on has two inputs
    rig.engine->setPlayheadBeats(0.0);
    rig.record();
    rig.play(static_cast<int64_t>(kRate * 2), 2);   // two inputs present
    rig.play(static_cast<int64_t>(kRate), 1);       // input 2 gone
    auto files = rig.stop();
    REQUIRE(files.size() == 1);
    CHECK(files[0].durationSeconds == Approx((173 + 87) * kBlock / kRate));   // whole blocks: 2 s + 1 s, silence kept its place
    CHECK_THAT(files[0].interruption, ContainsSubstring("its input disappeared from the audio device at 0:02"));
}

TEST_CASE("F57 s3: Record leaves a marker saying where the take belongs; Stop removes it",
          "[f57][f57s3][marker]") {
    Rig rig;
    rig.engine->setDeviceLatency(441, 441);         // 882 frames = 0.02 s
    rig.engine->setPlayheadBeats(8.0);
    rig.record();
    auto markers = rig.recordedDir().findChildFiles(juce::File::findFiles, false, "*.recording.json");
    REQUIRE(markers.size() == 1);
    const auto found = findInterruptedTakes(rig.recordedDir(), juce::File(rig.project.projectFilePath));
    REQUIRE(found.size() == 1);
    CHECK(found[0].marker.trackId == "voice");
    CHECK(found[0].marker.trackName == "Voice");
    CHECK(found[0].marker.firstPassStartBeat == Approx(8.0));
    CHECK(found[0].marker.latencySeconds == Approx(0.02));
    rig.play(static_cast<int64_t>(kRate * 0.5));
    rig.stop();
    CHECK_FALSE(markers[0].exists());
}

TEST_CASE("F57 s3: a take left recording by a crash is offered, added from a repaired copy where it was played, "
          "and the original is never touched",
          "[f57][f57s3][recovery]") {
    Rig rig;
    rig.project.tracks[0].isArmed = false;
    const juce::File song(rig.project.projectFilePath);
    rig.recordedDir().createDirectory();
    // What a crash leaves: two passes with their headers still claiming 0, and the marker.
    const juce::File pass1 = rig.recordedDir().getChildFile("track_voice_crash.wav");
    const juce::File pass2 = rig.recordedDir().getChildFile("track_voice_crash_pass_2.wav");
    const juce::File spare = rig.recordedDir().getChildFile("track_voice_crash_pass_3.wav");
    writeWav(pass1, 44100, 0.5f); leaveHeaderAsAtStart(pass1);
    writeWav(pass2, 22050, 0.5f); leaveHeaderAsAtStart(pass2);
    writeWav(spare, 0, 0.0f);                       // built ahead for a cycle that never came
    TakeMarker m;
    m.songFileName = "song.tocco"; m.trackId = "voice"; m.trackName = "Voice";
    m.firstPassStartBeat = 8.0; m.laterPassStartBeat = 16.0; m.latencySeconds = 0.02;
    REQUIRE(writeTakeMarker(pass1, m).empty());
    // A marker of ANOTHER song in the same folder is not this song's business.
    TakeMarker other = m; other.songFileName = "other.tocco";
    writeWav(rig.recordedDir().getChildFile("other.wav"), 100, 0.5f);
    REQUIRE(writeTakeMarker(rig.recordedDir().getChildFile("other.wav"), other).empty());
    const auto originalBytes = bytesOf(pass1);

    auto takes = interruptedTakesForSong(rig.project);
    REQUIRE(takes.size() == 1);
    REQUIRE(takes[0].passes.size() == 2);           // the empty spare is not a pass
    CHECK(takes[0].totalSeconds() == Approx(1.5));

    UndoStack stack;
    REQUIRE(stack.executeCommand(std::make_unique<RecoverInterruptedTakesCommand>(takes, rig.engine.get()), rig.project));
    CHECK_THAT(stack.getLastResultMessage(), ContainsSubstring("Added 1 take(s) that were still recording when Tocco closed: Voice 0:01"));
    const auto& regions = rig.project.tracks[0].regions;
    REQUIRE(regions.size() == 2);
    CHECK(regions[0].startBeat == Approx(8.0 - 0.04));    // 0.02 s earlier at 2 beats per second
    CHECK(regions[0].lengthBeats == Approx(2.0));         // 1 s
    CHECK(regions[1].startBeat == Approx(16.0 - 0.04));   // pass 2 at the cycle start
    CHECK(regions[0].takes[0].label == "Recovered take");
    CHECK(bytesOf(pass1) == originalBytes);
    CHECK(framesReadable(rig.recordedDir().getChildFile("track_voice_crash_recovered.wav")) == 44100);
    CHECK_FALSE(rig.engine->isRecording());               // nothing armed, monitored or recorded
    CHECK_FALSE(rig.project.tracks[0].isArmed);
    CHECK(interruptedTakesForSong(rig.project).empty());  // not offered twice
    CHECK(markerFileFor(pass1).getSiblingFile(pass1.getFileName() + ".recording.recovered.json").exists());

    REQUIRE(stack.undo(rig.project));
    CHECK(rig.project.tracks[0].regions.empty());
    CHECK(pass1.existsAsFile());
}

TEST_CASE("F57 s3: leaving interrupted takes out keeps their files; a take whose track is gone stays offered",
          "[f57][f57s3][recovery]") {
    Rig rig;
    rig.recordedDir().createDirectory();
    const juce::File a = rig.recordedDir().getChildFile("a.wav");
    const juce::File b = rig.recordedDir().getChildFile("b.wav");
    writeWav(a, 4410, 0.5f); leaveHeaderAsAtStart(a);
    writeWav(b, 4410, 0.5f); leaveHeaderAsAtStart(b);
    TakeMarker m; m.songFileName = "song.tocco"; m.trackId = "voice"; m.trackName = "Voice";
    REQUIRE(writeTakeMarker(a, m).empty());
    TakeMarker gone = m; gone.trackId = "deleted_track"; gone.trackName = "Old Bass";
    REQUIRE(writeTakeMarker(b, gone).empty());

    // The track for b no longer exists: a is added, b is named and kept for later.
    {
        UndoStack stack;
        REQUIRE(stack.executeCommand(std::make_unique<RecoverInterruptedTakesCommand>(
                    interruptedTakesForSong(rig.project), rig.engine.get()), rig.project));
        CHECK_THAT(stack.getLastResultMessage(), ContainsSubstring("Old Bass: that track is no longer in the song"));
    }
    auto left = interruptedTakesForSong(rig.project);
    REQUIRE(left.size() == 1);
    CHECK(left[0].marker.trackId == "deleted_track");

    CHECK_THAT(leaveInterruptedTakesOut(left), ContainsSubstring("will not be offered again"));
    CHECK(interruptedTakesForSong(rig.project).empty());
    CHECK(b.existsAsFile());
}

TEST_CASE("F57 s3: a take file that cannot be opened refuses Record with the path, and leaves no take open",
          "[f57][f57s3][open]") {
    Rig rig;
    rig.recordedDir().createDirectory();
    // A folder sitting where the take file must go: nothing can open it for writing.
    const juce::File blocked = rig.recordedDir().getChildFile("blocked.wav");
    REQUIRE(blocked.createDirectory());
    std::map<std::string, AudioEngine::RecordingFileInfo> paths;
    paths["voice"] = {blocked.getFullPathName().toStdString(), 0, 1};
    const auto result = rig.engine->startAudioRecording(paths, 0.0);
    CHECK_FALSE(result.success);
    CHECK_THAT(result.errorString, ContainsSubstring("blocked.wav"));
    std::vector<AudioEngine::RecordedAudioFile> files;
    rig.engine->stopAudioRecording(files);
    CHECK(files.empty());                                  // no take was ever open
    CHECK(rig.engine->takeLossesFromLastStop().empty());   // and nothing is reported as lost
    CHECK(blocked.isDirectory());                          // nothing was deleted to make room
}