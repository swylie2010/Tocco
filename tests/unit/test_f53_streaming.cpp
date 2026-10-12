/* ---------------------------------------------------------------------------
   F53 s2 -- Room for the Song: long audio is streamed through a read-ahead
   window instead of being decoded whole.

   WHAT THIS FILE PROVES (the spec's stage-2 proof, clause by clause).
   1. Same fixture, both paths: an export through the window is sample-for-
      sample the export from the whole decoded file -- and the window really was
      used (streams opened), so the match is not two runs of the old path.
   2. First and last impulses land where independent arithmetic says: region
      start + (impulse frame - clip start frame).
   3. Ten files, a hundred regions: nothing is decoded whole, and the memory is
      one window per region playback will reach within 3 s (F53 s4 Q5; it was one
      per region) -- the same whatever the file length.
      Removing the regions releases every window once the audio thread lets go.
   8. (Q5) A window is taken back before playback arrives -- straight ahead or
      through a cycle wrap -- and let go after it leaves, never while the audio
      thread is reading it.
   4. A jump (seek) plays silence while the new window fills, is counted as a
      jump, then plays exactly the frames the timeline names.
   5. Read-ahead that keeps up gives zero "fell behind"; with the read-ahead
      REMOVED the same playback falls behind and says so. A plant that disables
      the read-ahead must fail (5a), not pass on silence.
   6. A file that stops reading fails the stream with its name -- a blocking
      (export) stream never hands back silence as success.
   7. The waveform of a streamed file is drawn from a small overview whose
      min/max match the file.

   COST (Rule 28). Writes at most ten 2-second and two 4-second 48 kHz WAVs
   (< 8 MB in all) to a private temp folder that is deleted at the end of each
   case (tests must not fill his disk: 2026-09-28). One real background-thread
   case paces itself for about one second. Measured addition: ~3 s.
   --------------------------------------------------------------------------- */

#include <catch2/catch_test_macros.hpp>
#include <engine/AllocationFaults.h>
#include <engine/AudioEngine.h>
#include <engine/MediaStream.h>
#include <engine/OfflineRenderService.h>
#include <engine/ResourceReport.h>
#include <state/StateModels.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_core/juce_core.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "TestFixtures.h"

using namespace MusiqueBox;
using TestFixtures::makeEngine;

namespace {

constexpr double kSR = 48000.0;

struct TempFolder {
    juce::File dir;
    TempFolder() {
        dir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                  .getChildFile("tocco_f53_stream_" + juce::Uuid().toString());
        dir.createDirectory();
    }
    ~TempFolder() { dir.deleteRecursively(); }
};

/** Streams every file for the life of the guard, for engines made inside it
    (OfflineRenderService makes its own). Restores the shipping default after. */
struct StreamEverything {
    uint64_t saved;
    explicit StreamEverything(uint64_t threshold = 0) : saved(AudioEngine::getStreamingThresholdForNewEngines()) {
        AudioEngine::setStreamingThresholdForNewEngines(threshold);
    }
    ~StreamEverything() { AudioEngine::setStreamingThresholdForNewEngines(saved); }
};

/** Left channel: a slow ramp (every frame a different, known value) with
    impulses of 0.9 at `impulses`. Right channel: minus the ramp. 32-bit float,
    so what is read back is exactly what was written. */
juce::File writeMarkedFile(const juce::File& file, double seconds, const std::vector<int>& impulses) {
    file.deleteFile();
    const int n = static_cast<int>(kSR * seconds);
    juce::AudioBuffer<float> buf(2, n);
    for (int i = 0; i < n; ++i) {
        const float ramp = 0.25f * static_cast<float>(i) / static_cast<float>(n);
        buf.setSample(0, i, ramp);
        buf.setSample(1, i, -ramp);
    }
    for (int at : impulses) buf.setSample(0, at, 0.9f);
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::AudioFormatWriter> w(wav.createWriterFor(new juce::FileOutputStream(file), kSR, 2, 32, {}, 0));
    REQUIRE(w != nullptr);
    REQUIRE(w->writeFromAudioSampleBuffer(buf, 0, n));
    return file;
}

/** What the file holds at `frame`, left channel, computed from the recipe --
    NOT read back through Tocco. */
float expectedLeft(int frame, int length) {
    return 0.25f * static_cast<float>(frame) / static_cast<float>(length);
}

ProjectState songWithOneRegion(const juce::File& f, double startBeat, double clipStartBeat, double lengthBeats) {
    ProjectState project;
    project.bpm = 120.0;
    // Audio resolves relative to the project, and a region plays its ACTIVE TAKE
    // (as test_f32c_sitting2's fixture does); without both it exports silence.
    project.projectFilePath = f.getParentDirectory().getChildFile("f53_stream.tocco").getFullPathName().toStdString();
    Track track;
    track.id = "trk_1";
    track.name = "Long file";
    track.type = TrackType::Audio;
    track.volumeDb = 0.0f;
    Region r;
    r.id = "rgn_1";
    r.type = RegionType::Audio;
    r.name = "Long";
    r.fileReference = f.getFullPathName().toStdString();
    r.startBeat = startBeat;
    r.clipStartBeat = clipStartBeat;
    r.lengthBeats = lengthBeats;
    Take take;
    take.takeId = "take_1";
    take.fileReference = r.fileReference;
    r.takes.push_back(take);
    r.activeTakeId = "take_1";
    track.regions.push_back(r);
    project.tracks.push_back(track);
    return project;
}

OfflineRenderResult exportSong(const ProjectState& project, double endBeat) {
    OfflineRenderParams params;
    params.startBeat = 0.0;
    params.endBeat = endBeat;
    params.sampleRate = kSR;
    return OfflineRenderService::renderToBuffer(project, params);
}

AudioEngine::EngineAudioRegion engineRegion(const juce::File& f, const std::string& id, double startBeat,
                                            double lengthBeats, double clipStartBeat = 0.0) {
    AudioEngine::EngineAudioRegion r;
    r.regionId = id;
    r.trackId = "";
    r.filePath = f.getFullPathName().toStdString();
    r.startBeat = startBeat;
    r.lengthBeats = lengthBeats;
    r.clipStartBeat = clipStartBeat;
    return r;
}

/** One block of the regions on track "" through the engine's own region
    renderer -- the function the audio callback calls -- with no mixer after it,
    so the samples can be compared exactly. Returns the left channel. */
std::vector<float> playBlock(AudioEngine& engine, double startBeat, int n = 512) {
    juce::AudioBuffer<float> out(2, n);
    out.clear();
    engine.renderTrackRegionsForTesting(out, "", startBeat, n);
    return std::vector<float>(out.getReadPointer(0), out.getReadPointer(0) + n);
}

void letTheAudioThreadLetGo(AudioEngine& engine) {
    juce::AudioBuffer<float> in(2, 512), out(2, 512);
    in.clear();
    juce::MidiBuffer midi;
    engine.processBlock(in, out, midi);
    engine.reclaimSnapshots();
}

std::vector<int> impulseFrames(const juce::AudioBuffer<float>& b) {
    std::vector<int> at;
    for (int i = 0; i < b.getNumSamples(); ++i)
        if (b.getSample(0, i) > 0.45f) at.push_back(i); // impulses 0.9 (x0.707 if the pan law applies); ramp <= 0.25
    return at;
}

} // namespace

TEST_CASE("F53 s2: an export through the read-ahead window is the export from the whole file",
          "[f53][streaming]") {
    TempFolder tmp;
    // 4 s file; clip starts 1 beat (24,000 frames) in; region at beat 2 (96,000... no:
    // at 120 BPM a beat is 0.5 s = 24,000 frames, so beat 2 = 48,000 frames).
    const std::vector<int> impulses{30000, 60000, 90000, 140000};
    auto f = writeMarkedFile(tmp.dir.getChildFile("long.wav"), 4.0, impulses);
    auto song = songWithOneRegion(f, 2.0, 1.0, 5.0); // plays file frames 24,000..144,000

    const auto openedBefore = MediaStream::openedCount();
    auto whole = exportSong(song, 8.0);
    REQUIRE(whole.success);
    CHECK(MediaStream::openedCount() == openedBefore); // the shipping threshold decodes a 4 s file whole

    OfflineRenderResult streamed;
    {
        StreamEverything guard;
        streamed = exportSong(song, 8.0);
    }
    REQUIRE(streamed.success);
    CHECK(MediaStream::openedCount() > openedBefore); // the window was really used

    REQUIRE(streamed.buffer.getNumSamples() == whole.buffer.getNumSamples());
    int differing = 0;
    for (int c = 0; c < 2; ++c)
        for (int i = 0; i < whole.buffer.getNumSamples(); ++i)
            if (streamed.buffer.getSample(c, i) != whole.buffer.getSample(c, i)) ++differing;
    CHECK(differing == 0);

    // Independent positions: output = 48,000 + (impulse - 24,000).
    const auto heard = impulseFrames(streamed.buffer);
    REQUIRE(heard.size() == impulses.size());
    CHECK(heard.front() == 48000 + (30000 - 24000));
    CHECK(heard.back() == 48000 + (140000 - 24000));
    // Nothing of the file before the clip start, nothing after the region ends.
    CHECK(streamed.buffer.getMagnitude(0, 0, 48000) == 0.0f);
    CHECK(streamed.buffer.getMagnitude(0, 48000 + 120000 + 1, streamed.buffer.getNumSamples() - 168001) == 0.0f);
}

TEST_CASE("F53 s2: ten long files and a hundred regions hold windows, not files",
          "[f53][streaming]") {
    TempFolder tmp;
    auto engine = makeEngine();
    engine->prepareToPlay(kSR, 512); // the fixtures run at 44.1 kHz; these files are 48 kHz
    engine->setStreamingThresholdBytes(0);
    engine->setStreamWindowSeconds(0.25); // 12,000 frames -> a 16,384-frame window
    engine->setMediaReadAheadThreadEnabledForTesting(false);

    // Requirement arithmetic: 16,384 window + 4,096 read chunk, 2 channels, 4 bytes.
    // + two cue slots of min(half the window, 1 s) = 8,192 frames each.
    constexpr uint64_t kOneWindow = (16384ull + 4096ull + 2ull * 8192ull) * 2ull * 4ull; // 294,912

    auto build = [&](double seconds) {
        std::vector<AudioEngine::EngineAudioRegion> regions;
        for (int i = 0; i < 10; ++i) {
            auto f = writeMarkedFile(tmp.dir.getChildFile("f" + std::to_string(i) + "_" + std::to_string(int(seconds)) + ".wav"),
                                     seconds, {});
            for (int k = 0; k < 10; ++k)
                regions.push_back(engineRegion(f, "r" + std::to_string(i) + "_" + std::to_string(k), (i * 10 + k) * 4.0, 2.0));
        }
        return regions;
    };

    // F53 s4 (Q5): only regions playback will reach within 3 s hold a window. At 120
    // BPM that is 6 beats: with the playhead at 0, the regions at beats 0 and 4. (Until
    // Q5 every one of the hundred held one: 286 MB in the qualification run.)
    engine->updateAudioRegions(build(2.0));
    auto c = engine->getMemoryCounters();
    CHECK(c.decodedMediaBytes == 0);
    CHECK(c.decodedFiles == 0);
    CHECK(c.streamedFiles == 10);
    CHECK(c.streamingRegions == 100);
    CHECK(c.streamWindowBytes == 2 * kOneWindow);

    // Twice as long a file: the window does not grow with it.
    engine->updateAudioRegions(build(4.0));
    c = engine->getMemoryCounters();
    CHECK(c.streamWindowBytes == 2 * kOneWindow);
    CHECK(c.decodedMediaBytes == 0);

    // The playhead moves to beat 200: the regions at 200 and 204 take a window at the
    // reader's first look; the two at 0 and 4 let go at the second (never read).
    letTheAudioThreadLetGo(*engine);
    engine->setPlayheadBeats(200.0);
    engine->serviceMediaStreamsForTesting();
    CHECK(engine->getMemoryCounters().streamWindowBytes == 4 * kOneWindow);
    engine->serviceMediaStreamsForTesting();
    CHECK(engine->getMemoryCounters().streamWindowBytes == 2 * kOneWindow);
    engine->setPlayheadBeats(0.0);

    // Remove every region: once the audio thread lets go, every window is gone.
    engine->updateAudioRegions({});
    letTheAudioThreadLetGo(*engine);
    letTheAudioThreadLetGo(*engine);
    c = engine->getMemoryCounters();
    CHECK(c.streamWindowBytes == 0);
    CHECK(c.streamingRegions == 0);
    engine.reset();
    CHECK(MediaStream::liveCount() == 0);
}

TEST_CASE("F53 s2: a jump waits for its window, then plays exactly the frames the timeline names",
          "[f53][streaming]") {
    TempFolder tmp;
    auto f = writeMarkedFile(tmp.dir.getChildFile("jump.wav"), 4.0, {});
    const int length = static_cast<int>(kSR * 4.0);
    auto engine = makeEngine();
    engine->prepareToPlay(kSR, 512); // the fixtures run at 44.1 kHz; these files are 48 kHz
    engine->setStreamingThresholdBytes(0);
    engine->setStreamWindowSeconds(0.25);
    engine->setMediaReadAheadThreadEnabledForTesting(false);
    engine->setBpm(120.0);
    engine->updateAudioRegions({engineRegion(f, "r", 0.0, 8.0)});
    letTheAudioThreadLetGo(*engine);

    // From the top: the window was filled when the song was loaded.
    auto first = playBlock(*engine, 0.0);
    CHECK(first[10] == expectedLeft(10, length));

    // Jump to beat 5 = 2.5 s = frame 120,000. The first block after it is silence
    // (the window is being moved), and it is counted as a jump, not a dropout.
    // Both counters count SILENT BLOCKS, so a person reads "how much was lost".
    auto jumped = playBlock(*engine, 5.0);
    CHECK(*std::max_element(jumped.begin(), jumped.end()) == 0.0f);
    auto c = engine->getMemoryCounters();
    CHECK(c.streamJumpWaits == 1);
    CHECK(c.streamFellBehind == 0);

    // The reader answers; the same place now plays the file's own frames.
    engine->serviceMediaStreamsForTesting();
    auto after = playBlock(*engine, 5.0);
    CHECK(after[0] == expectedLeft(120000, length));
    CHECK(after[511] == expectedLeft(120511, length));
}

TEST_CASE("F53 s2: playback that outruns its read-ahead falls behind and says so",
          "[f53][streaming]") {
    TempFolder tmp;
    auto f = writeMarkedFile(tmp.dir.getChildFile("run.wav"), 2.0, {});
    const int length = static_cast<int>(kSR * 2.0);
    auto setUp = [&] {
        auto engine = makeEngine();
        engine->prepareToPlay(kSR, 512); // the fixtures run at 44.1 kHz; these files are 48 kHz
        engine->setStreamingThresholdBytes(0);
        engine->setStreamWindowSeconds(0.25);
        engine->setMediaReadAheadThreadEnabledForTesting(false);
        engine->setBpm(120.0);
        engine->updateAudioRegions({engineRegion(f, "r", 0.0, 4.0)});
        letTheAudioThreadLetGo(*engine);
        return engine;
    };
    const double beatsPerBlock = 512.0 / 24000.0;
    const int blocks = 150; // 76,800 frames: far past a 16,384-frame window

    SECTION("with the read-ahead keeping up: every block is the file, nothing fell behind") {
        auto engine = setUp();
        int wrong = 0;
        for (int b = 0; b < blocks; ++b) {
            engine->serviceMediaStreamsForTesting(); // the reader's turn, between blocks
            auto out = playBlock(*engine, b * beatsPerBlock);
            if (out[100] != expectedLeft(b * 512 + 100, length)) ++wrong;
        }
        CHECK(wrong == 0);
        CHECK(engine->getMemoryCounters().streamFellBehind == 0);
    }
    SECTION("with the read-ahead removed: it falls behind, counted, and plays silence rather than old audio") {
        auto engine = setUp();
        int silent = 0;
        for (int b = 0; b < blocks; ++b) {
            auto out = playBlock(*engine, b * beatsPerBlock);
            if (*std::max_element(out.begin(), out.end()) == 0.0f) ++silent;
        }
        const auto c = engine->getMemoryCounters();
        CHECK(c.streamFellBehind > 0);
        CHECK(silent == c.streamFellBehind);
        CHECK(silent >= blocks - 16384 / 512);
    }
}

TEST_CASE("F53 s2: the real read-ahead thread keeps up with real-time playback",
          "[f53][streaming]") {
    TempFolder tmp;
    auto f = writeMarkedFile(tmp.dir.getChildFile("live.wav"), 2.0, {});
    const int length = static_cast<int>(kSR * 2.0);
    auto engine = makeEngine();
    engine->prepareToPlay(kSR, 512); // the fixtures run at 44.1 kHz; these files are 48 kHz
    engine->setStreamingThresholdBytes(0);
    engine->setStreamWindowSeconds(0.25);
    engine->setBpm(120.0);
    engine->updateAudioRegions({engineRegion(f, "r", 0.0, 4.0)});
    letTheAudioThreadLetGo(*engine);

    // ~1 s of playback at real-time pace (512 frames = 10.7 ms).
    const double beatsPerBlock = 512.0 / 24000.0;
    int wrong = 0;
    for (int b = 0; b < 90; ++b) {
        auto out = playBlock(*engine, b * beatsPerBlock);
        if (out[100] != expectedLeft(b * 512 + 100, length)) ++wrong;
        std::this_thread::sleep_for(std::chrono::microseconds(10667));
    }
    CHECK(wrong == 0);
    CHECK(engine->getMemoryCounters().streamFellBehind == 0);
}

namespace {
/** A reader that serves real frames until `failAt`, then refuses. */
class FailingReader : public juce::AudioFormatReader {
public:
    FailingReader(int64_t length, int64_t failAt) : juce::AudioFormatReader(nullptr, "Failing"), mFailAt(failAt) {
        sampleRate = kSR;
        bitsPerSample = 32;
        lengthInSamples = length;
        numChannels = 1;
        usesFloatingPointData = true;
    }
    bool readSamples(int* const* dest, int numDestChannels, int startOffset, juce::int64 start, int n) override {
        if (start + n > mFailAt) return false;
        for (int c = 0; c < numDestChannels; ++c)
            if (dest[c] != nullptr)
                for (int i = 0; i < n; ++i) reinterpret_cast<float*>(dest[c])[startOffset + i] = 0.5f;
        return true;
    }
private:
    int64_t mFailAt;
};
} // namespace

TEST_CASE("F53 s2: a file that stops reading fails the stream by name, never as silence",
          "[f53][streaming]") {
    std::string why;
    auto s = MediaStream::open(std::make_unique<FailingReader>(200000, 60000), "stem_bass.wav",
                               0.25, 0, MediaStream::Mode::Blocking, why);
    REQUIRE(s != nullptr);
    // The export's order: fill the block's frames (may wait on disk), then the
    // render asks the window for them without touching the file.
    CHECK(s->fillNow(0, 512));
    CHECK(s->prepareRange(0, 512) == MediaStream::Fetch::Ready);
    CHECK(s->sampleAt(0, 100) == 0.5f);
    CHECK_FALSE(s->fillNow(59900, 60400));
    CHECK(s->hasFailed());
    CHECK(s->failureReason().find("stem_bass.wav") != std::string::npos);
    CHECK(s->prepareRange(59900, 60400) == MediaStream::Fetch::Failed);
    // Failed stays failed: a later block must not quietly read on.
    CHECK_FALSE(s->fillNow(0, 512));
    CHECK(s->prepareRange(0, 512) == MediaStream::Fetch::Failed);
}

TEST_CASE("F53 s2: the audio path never reads the file, even for an export",
          "[f53][streaming]") {
    // A Blocking stream whose window was NOT filled for the block: the render
    // must play silence and count it -- not reach for the disk -- and that count
    // is what makes the export refuse to finish.
    std::string why;
    auto s = MediaStream::open(std::make_unique<FailingReader>(200000, 200000), "stem_keys.wav",
                               0.25, 0, MediaStream::Mode::Blocking, why);
    REQUIRE(s != nullptr);
    const auto before = s->fellBehindCount() + s->jumpWaitCount();
    CHECK(s->prepareRange(100000, 100512) == MediaStream::Fetch::Waiting);
    CHECK(s->fellBehindCount() + s->jumpWaitCount() == before + 1);
    CHECK_FALSE(s->hasFailed());
}

TEST_CASE("F53 s2: a streamed file's waveform comes from an overview that matches the file",
          "[f53][streaming]") {
    TempFolder tmp;
    auto f = writeMarkedFile(tmp.dir.getChildFile("wave.wav"), 2.0, {6400, 70000});
    auto engine = makeEngine();
    engine->prepareToPlay(kSR, 512); // the fixtures run at 44.1 kHz; these files are 48 kHz
    engine->setStreamingThresholdBytes(0);
    engine->setMediaReadAheadThreadEnabledForTesting(false);
    const std::string path = f.getFullPathName().toStdString();
    engine->updateAudioRegions({engineRegion(f, "r", 0.0, 4.0)});

    CHECK(engine->getAudioBuffer(path) == nullptr); // not decoded whole
    auto ov = engine->getWaveformOverview(path);
    REQUIRE(ov != nullptr);
    CHECK(ov->numFrames == 96000);
    float lo = 0, hi = 0;
    ov->minMax(6400, 6464, lo, hi); // one bucket holding the first impulse
    CHECK(hi == 0.9f);
    ov->minMax(0, 6400, lo, hi); // before it: the ramp only
    CHECK(hi == expectedLeft(6399, 96000));
    CHECK(engine->getAudioFileLengthFrames(path) == 96000);
    CHECK(engine->getAudioFileLengthFrames(path + ".missing") == -1);
}

TEST_CASE("F53 s2: a song stamped with its own tempo streams; one that must be stretched does not",
          "[f53][streaming]") {
    // Found on Sowily's live app, 2026-09-28: a 3 min 23 s song over the threshold
    // was decoded whole, because a plain drop stamps the region with the song's own
    // tempo ("already matches") and the first rule treated every stamp as a stretch.
    TempFolder tmp;
    auto f = writeMarkedFile(tmp.dir.getChildFile("stamped.wav"), 2.0, {});
    auto engine = makeEngine();
    engine->prepareToPlay(kSR, 512); // the fixtures run at 44.1 kHz; these files are 48 kHz
    engine->setStreamingThresholdBytes(0);
    engine->setMediaReadAheadThreadEnabledForTesting(false);
    engine->setBpm(120.0);

    auto same = engineRegion(f, "r", 0.0, 4.0); // 2 s = 4 beats at 120
    same.loopOriginalBpm = 120.0;               // stamped with the song's own tempo
    engine->updateAudioRegions({same});
    auto c = engine->getMemoryCounters();
    CHECK(c.streamedFiles == 1);
    CHECK(c.decodedFiles == 0);

    // Played at 100 BPM, fitted to 120: 2 s of material (3.333 of its own beats)
    // must play in 1.667 s. That IS a stretch, and the stretcher needs the take.
    auto fitted = engineRegion(f, "r", 0.0, 2.0 * 100.0 / 60.0);
    fitted.loopOriginalBpm = 100.0;
    fitted.loopBpmPolicy = "applied";
    engine->updateAudioRegions({fitted});
    c = engine->getMemoryCounters();
    CHECK(c.streamedFiles == 0);
    CHECK(c.decodedFiles == 1);
}

TEST_CASE("F53 s2: a cycle wrap on a streamed file plays at once, from the cue",
          "[f53][streaming]") {
    // Before the cue, every wrap back to the cycle start on a long file was a jump:
    // one silent block while the window refilled, at every pass of the cycle.
    TempFolder tmp;
    auto f = writeMarkedFile(tmp.dir.getChildFile("cycle.wav"), 4.0, {});
    const int length = static_cast<int>(kSR * 4.0);
    auto engine = makeEngine();
    engine->prepareToPlay(kSR, 512); // the fixtures run at 44.1 kHz; these files are 48 kHz
    engine->setStreamingThresholdBytes(0);
    engine->setStreamWindowSeconds(0.25); // 16,384-frame window; cue 8,192 frames
    engine->setMediaReadAheadThreadEnabledForTesting(false);
    engine->setBpm(120.0);
    engine->setCycleRegion(0.0, 6.0);
    engine->setCycleEnabled(true);
    engine->updateAudioRegions({engineRegion(f, "r", 0.0, 8.0)});
    letTheAudioThreadLetGo(*engine);

    // Play 60 blocks (30,720 frames -- frame 0 has long left the 16,384-frame
    // window) with the reader keeping up between blocks.
    const double beatsPerBlock = 512.0 / 24000.0;
    for (int b = 0; b < 60; ++b) {
        engine->serviceMediaStreamsForTesting();
        playBlock(*engine, b * beatsPerBlock);
    }
    const auto before = engine->getMemoryCounters();

    // The wrap: back to beat 0 with NO reader turn in between. It plays the file's
    // own first frames at once -- and so does the block after it.
    auto wrapped = playBlock(*engine, 0.0);
    CHECK(wrapped[10] == expectedLeft(10, length));
    CHECK(wrapped[511] == expectedLeft(511, length));
    auto next = playBlock(*engine, beatsPerBlock);
    CHECK(next[0] == expectedLeft(512, length));
    auto c = engine->getMemoryCounters();
    CHECK(c.streamJumpWaits == before.streamJumpWaits);
    CHECK(c.streamFellBehind == before.streamFellBehind);

    // The cue is for the wrap, not magic: a seek somewhere else still waits a block.
    auto elsewhere = playBlock(*engine, 5.0);
    CHECK(*std::max_element(elsewhere.begin(), elsewhere.end()) == 0.0f);
    CHECK(engine->getMemoryCounters().streamJumpWaits == before.streamJumpWaits + 1);
}

TEST_CASE("F53 s2: the memory report never says a streamed song has no audio",
          "[f53][streaming]") {
    // Sowily's live app, 2026-09-28, his song streamed: the report read "Your song's
    // audio files: 0 KB (0 files, used by 1 region)" -- as if the song were empty.
    ResourceReport r;
    r.engine.regionsReferencingMedia = 1;
    r.engine.streamedFiles = 1;
    r.engine.streamingRegions = 1;
    r.engine.streamWindowBytes = 2996224;
    r.engine.waveformOverviewBytes = 1216320;
    auto text = resourceReportForPerson(r);
    CHECK(text.find("0 files") == std::string::npos);
    CHECK(text.find("Long files played straight from disk: 1 file, used by 1 region") != std::string::npos);

    // One file loaded whole and one streamed: each line counts only its own regions.
    r.engine.decodedFiles = 1;
    r.engine.decodedMediaBytes = 384000;
    r.engine.regionsReferencingMedia = 3; // 2 on the loaded file, 1 on the streamed one
    text = resourceReportForPerson(r);
    CHECK(text.find("loaded into memory: 375 KB (1 file, used by 2 regions)") != std::string::npos);
    CHECK(text.find("played straight from disk: 1 file, used by 1 region") != std::string::npos);
}

namespace {
/** Install finished background renders (headless tests have no message loop to do
    it) until `regionId` is Ready or `limit` passes -- a clock deadline, Rule 23. */
bool stretchMadeWithin(AudioEngine& engine, const std::string& regionId, std::chrono::seconds limit) {
    const auto until = std::chrono::steady_clock::now() + limit;
    while (std::chrono::steady_clock::now() < until) {
        engine.installPreparedTimingRenders();
        if (engine.getRegionStretchStatus(regionId) == StretchStatus::Ready) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return false;
}

/** A 220 Hz tone, 16-bit. The marked ramp above is nearly DC, which a stretcher
    flattens to silence -- a comparison of two silences proves nothing. */
juce::File writeToneFile(const juce::File& file, double seconds) {
    file.deleteFile();
    const int n = static_cast<int>(kSR * seconds);
    juce::AudioBuffer<float> buf(2, n);
    for (int i = 0; i < n; ++i) {
        const float v = 0.3f * std::sin(2.0f * 3.14159265f * 220.0f * static_cast<float>(i) / static_cast<float>(kSR));
        buf.setSample(0, i, v);
        buf.setSample(1, i, v);
    }
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::AudioFormatWriter> w(wav.createWriterFor(new juce::FileOutputStream(file), kSR, 2, 16, {}, 0));
    REQUIRE(w != nullptr);
    REQUIRE(w->writeFromAudioSampleBuffer(buf, 0, n));
    return file;
}
} // namespace

TEST_CASE("F53 s4 (Q6): a long file lets go of its whole decode once its stretches are made",
          "[f53][streaming][stretch][q6]") {
    // Found by the qualification run: one stretched region kept its whole 5-minute file
    // decoded for good, beside regions that could have streamed it -- seven files,
    // 769 MB. The stretch is made FROM the whole file; once it is made, the file is not.
    TempFolder tmp;
    auto f = writeToneFile(tmp.dir.getChildFile("long.wav"), 4.0);
    auto engine = makeEngine();
    engine->prepareToPlay(kSR, 512); // the fixtures run at 44.1 kHz; these files are 48 kHz
    engine->setStreamingThresholdBytes(0);
    engine->setMediaReadAheadThreadEnabledForTesting(false);
    engine->setPrepareStretchesInBackground(true); // the shipping path: stretches are jobs
    engine->setBpm(100.0);

    auto plain = engineRegion(f, "plain", 0.0, 4.0);  // no tempo of its own: plays straight
    auto fitted = engineRegion(f, "fitted", 8.0, 4.0); // recorded at 120, played at 100: a stretch
    fitted.loopOriginalBpm = 120.0;
    fitted.loopBpmPolicy = "applied";
    const std::vector<AudioEngine::EngineAudioRegion> song{plain, fitted};

    engine->updateAudioRegions(song);
    CHECK(engine->getRegionStretchStatus("fitted") == StretchStatus::Pending);
    // Since the stretch job reads its piece from disk (F53 s4, notes 4.6 item 1), the file is
    // not held whole even while the stretch is made; the preview streams. (Q6 held it here.)
    CHECK(engine->getMemoryCounters().decodedFiles == 0);

    REQUIRE(stretchMadeWithin(*engine, "fitted", std::chrono::seconds(20)));
    const auto stretch = engine->getRegionPreparedBuffer("fitted");
    REQUIRE(stretch != nullptr);
    // Any edit re-syncs. BEFORE the audio thread lets go, so the old snapshot still
    // holds the decoded file and the shared shelf could hand it straight back.
    engine->updateAudioRegions(song);
    auto c = engine->getMemoryCounters();
    CHECK(c.decodedFiles == 0);
    CHECK(c.decodedMediaBytes == 0);
    CHECK(c.streamedFiles == 1);
    CHECK(c.streamingRegions == 1);                                  // the plain region only
    CHECK(engine->getRegionPreparedBuffer("fitted") == stretch);    // the same stretch, not made again
    CHECK(engine->getRegionStretchStatus("fitted") == StretchStatus::Ready);
    // Its waveform is still drawn: summarised from the copy in memory before it was let
    // go (no second whole-file read). The tone peaks at 0.3 (16-bit: within 1e-4).
    const auto overview = engine->getWaveformOverview(f.getFullPathName().toStdString());
    REQUIRE(overview != nullptr);
    CHECK(overview->numFrames == static_cast<int64_t>(kSR * 4.0));
    float lo = 0.0f, hi = 0.0f;
    overview->minMax(0, overview->numFrames, lo, hi);
    CHECK(std::abs(hi - 0.3f) < 1e-4f);
    CHECK(std::abs(lo + 0.3f) < 1e-4f);

    // The fitted region still SOUNDS stretched: identical to an engine that holds the
    // whole file (the shipping threshold decodes a 4 s file) and stretches on the spot.
    auto reference = makeEngine();
    reference->prepareToPlay(kSR, 512);
    reference->setBpm(100.0);
    reference->updateAudioRegions(song);
    REQUIRE(reference->getMemoryCounters().decodedFiles == 1);
    REQUIRE(reference->getRegionStretchStatus("fitted") == StretchStatus::Ready);
    letTheAudioThreadLetGo(*engine); // each audio thread picks up its newest song
    letTheAudioThreadLetGo(*reference);
    const auto heard = playBlock(*engine, 8.5);
    const auto expected = playBlock(*reference, 8.5);
    CHECK(*std::max_element(expected.begin(), expected.end()) > 0.1f); // not a silent comparison
    CHECK(heard == expected);
    // And the plain region streams the file as it is.
    engine->serviceMediaStreamsForTesting();
    const auto plainHeard = playBlock(*engine, 0.5);
    CHECK(*std::max_element(plainHeard.begin(), plainHeard.end()) > 0.1f);
    CHECK(plainHeard == playBlock(*reference, 0.5));

    // A tempo change needs a new stretch. Q6 decoded the file again while it was made;
    // now the job reads its piece from disk and the file is never held whole.
    engine->setBpm(90.0);
    engine->updateAudioRegions(song);
    CHECK(engine->getRegionStretchStatus("fitted") == StretchStatus::Pending);
    CHECK(engine->getMemoryCounters().decodedFiles == 0);
    REQUIRE(stretchMadeWithin(*engine, "fitted", std::chrono::seconds(20)));
    engine->updateAudioRegions(song);
    CHECK(engine->getMemoryCounters().decodedFiles == 0);
}

// ---------------------------------------------------------------------------
// F53 s4 (Q5): only the windows playback will reach soon hold memory.
// ---------------------------------------------------------------------------

namespace {
/** The engine settings every Q5 case shares: 48 kHz, everything streamed, a
    16,384-frame window, and the test as the reader (no background thread). */
std::unique_ptr<AudioEngine> q5Engine() {
    auto engine = makeEngine();
    engine->prepareToPlay(kSR, 512);
    engine->setStreamingThresholdBytes(0);
    engine->setStreamWindowSeconds(0.25);
    engine->setMediaReadAheadThreadEnabledForTesting(false);
    engine->setBpm(120.0); // 2 beats a second: the 3-second horizon is 6 beats
    return engine;
}

// 16,384 window + 4,096 read chunk + two 8,192-frame cue slots, 2 channels, 4 bytes.
constexpr uint64_t kQ5OneWindow = (16384ull + 4096ull + 2ull * 8192ull) * 2ull * 4ull;

MediaStream& streamOf(AudioEngine& engine, const std::string& regionId) {
    const auto* state = engine.getAudioState();
    REQUIRE(state != nullptr);
    auto it = state->regionStreams.find(regionId);
    REQUIRE(it != state->regionStreams.end());
    REQUIRE(it->second != nullptr);
    return *it->second;
}
} // namespace

TEST_CASE("F53 s4 (Q5): which regions playback reaches soon -- straight ahead and through a cycle wrap",
          "[f53][streaming][q5]") {
    TimelineNow now;
    now.aheadBeats = 6.0; // 3 s at 120 BPM
    now.playheadBeat = 10.0;
    CHECK(timelineReachesSoon(8.0, 12.0, now));        // under the playhead
    CHECK(timelineReachesSoon(16.0, 20.0, now));       // starts exactly 6 beats ahead
    CHECK_FALSE(timelineReachesSoon(16.5, 20.0, now)); // just past the horizon
    CHECK_FALSE(timelineReachesSoon(2.0, 10.0, now));  // already behind (ends where we are)
    CHECK_FALSE(timelineReachesSoon(2.0, 6.0, now));

    // Cycle 0..12 at playhead 10: the wrap is 2 beats away.
    now.cycling = true;
    now.cycleStartBeat = 0.0;
    now.cycleEndBeat = 12.0;
    CHECK(timelineReachesSoon(0.0, 4.0, now));          // entered at the wrap: 2 beats
    CHECK(timelineReachesSoon(4.0, 6.0, now));          // 2 + 4 = 6 beats
    CHECK_FALSE(timelineReachesSoon(5.0, 6.0, now));    // 2 + 5 = 7 beats
    CHECK(timelineReachesSoon(-4.0, 1.0, now));         // spans the cycle start: entered AT it
    CHECK_FALSE(timelineReachesSoon(14.0, 20.0, now));  // after the cycle: a wrap never gets there
    now.playheadBeat = 4.0;                             // early in the pass: 8 beats to the wrap
    CHECK_FALSE(timelineReachesSoon(0.0, 2.0, now));
    now.cycleEndBeat = 0.2;                             // a cycle processBlock ignores
    now.playheadBeat = 0.1;
    CHECK_FALSE(timelineReachesSoon(-8.0, -7.0, now));
}

TEST_CASE("F53 s4 (Q5): the horizon is three seconds on the tempo map, not at one tempo",
          "[f53][streaming][q5]") {
    // A song that halves its tempo at beat 8: from beat 6, three seconds reach
    // beat 8 in one second (120 BPM) and then 2 more beats in two seconds (60 BPM).
    auto engine = q5Engine();
    TempoMap map;
    TempoEvent start, slow;
    start.startBeat = 0.0;
    start.bpm = 120.0;
    slow.startBeat = 8.0;
    slow.bpm = 60.0;
    map.events = {start, slow};
    engine->setTempoMap(map);
    engine->setPlayheadBeats(6.0);
    TempFolder tmp;
    auto f = writeMarkedFile(tmp.dir.getChildFile("map.wav"), 2.0, {});
    engine->updateAudioRegions({engineRegion(f, "near", 9.5, 1.0), engineRegion(f, "far", 10.5, 1.0)});
    CHECK_FALSE(streamOf(*engine, "near").isParked()); // 3.5 beats ahead: within beat 10
    CHECK(streamOf(*engine, "far").isParked());         // at one tempo (6 beats ahead) it would not be
}

TEST_CASE("F53 s4 (Q5): a window is taken back before playback arrives, and let go after it leaves",
          "[f53][streaming][q5]") {
    TempFolder tmp;
    auto f = writeMarkedFile(tmp.dir.getChildFile("far.wav"), 4.0, {});
    const int length = static_cast<int>(kSR * 4.0);
    auto engine = q5Engine();
    engine->updateAudioRegions({engineRegion(f, "r", 20.0, 4.0)}); // beats 20-24; playhead at 0
    letTheAudioThreadLetGo(*engine);

    // Opened far away: the file is open, no memory is set aside.
    CHECK(streamOf(*engine, "r").isParked());
    auto c = engine->getMemoryCounters();
    CHECK(c.streamingRegions == 1);
    CHECK(c.streamWindowBytes == 0);

    // Playback 4 beats (2 s) short of it: one look by the reader takes the window back.
    engine->setPlayheadBeats(16.0);
    engine->serviceMediaStreamsForTesting();
    CHECK_FALSE(streamOf(*engine, "r").isParked());
    CHECK(engine->getMemoryCounters().streamWindowBytes == kQ5OneWindow);

    // Playback arrives: the region's first block is its file's first frames, at once.
    auto first = playBlock(*engine, 20.0);
    CHECK(first[10] == expectedLeft(10, length));
    CHECK(first[511] == expectedLeft(511, length));
    c = engine->getMemoryCounters();
    CHECK(c.streamJumpWaits == 0);
    CHECK(c.streamFellBehind == 0);

    // Playback leaves. The first look after a read keeps the window (a region just
    // played might be mid-block); the second, with nothing read between, lets go.
    engine->setPlayheadBeats(100.0);
    engine->serviceMediaStreamsForTesting();
    CHECK_FALSE(streamOf(*engine, "r").isParked());
    engine->serviceMediaStreamsForTesting();
    CHECK(streamOf(*engine, "r").isParked());
    CHECK(engine->getMemoryCounters().streamWindowBytes == 0);

    // A seek straight into it while parked: silence for that block, counted as a jump
    // (not a dropout), then the file's own frames from exactly there.
    auto jumped = playBlock(*engine, 21.0); // 1 beat in = 0.5 s = frame 24,000
    CHECK(*std::max_element(jumped.begin(), jumped.end()) == 0.0f);
    c = engine->getMemoryCounters();
    CHECK(c.streamJumpWaits == 1);
    CHECK(c.streamFellBehind == 0);
    engine->serviceMediaStreamsForTesting();
    auto after = playBlock(*engine, 21.0);
    CHECK(after[0] == expectedLeft(24000, length));
    CHECK(after[511] == expectedLeft(24511, length));
    // Being read keeps it, wherever the playhead says it is.
    engine->serviceMediaStreamsForTesting();
    CHECK_FALSE(streamOf(*engine, "r").isParked());
}

TEST_CASE("F53 s4 (Q5): a window the audio thread is reading is never let go under it",
          "[f53][streaming][q5]") {
    TempFolder tmp;
    auto f = writeMarkedFile(tmp.dir.getChildFile("held.wav"), 2.0, {});
    const int length = static_cast<int>(kSR * 2.0);
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    std::string why;
    auto s = MediaStream::open(formats, f, 0.25, 0, MediaStream::Mode::RealTime, why);
    REQUIRE(s != nullptr);
    s->setWakeSpan(0.0, 4.0, 0);
    TimelineNow far;
    far.playheadBeat = 100.0;

    // The audio thread is inside a block (prepareRange, no endBlock yet).
    REQUIRE(s->prepareRange(0, 512) == MediaStream::Fetch::Ready);
    s->planAhead(far); // read since the last look: kept
    s->planAhead(far); // far twice, nothing read -- but the block still holds it
    CHECK_FALSE(s->isParked());
    CHECK(s->bytes() > 0);
    CHECK(s->sampleAt(0, 100) == expectedLeft(100, length)); // still the file's frames

    s->endBlock();
    s->planAhead(far);
    CHECK(s->isParked());
    CHECK(s->bytes() == 0);

    // Asked for again: silence while parked, then the reader takes it back.
    CHECK(s->prepareRange(512, 1024) == MediaStream::Fetch::Waiting);
    s->endBlock();
    while (s->service()) {}
    CHECK_FALSE(s->isParked());
    REQUIRE(s->prepareRange(512, 1024) == MediaStream::Fetch::Ready);
    CHECK(s->sampleAt(0, 512) == expectedLeft(512, length));
    CHECK(s->sampleAt(0, 1023) == expectedLeft(1023, length));
    s->endBlock();
    CHECK(s->jumpWaitCount() == 1);
    CHECK(s->fellBehindCount() == 0);
}

TEST_CASE("F53 s4 fault: a parked window Windows will not give memory back for fails by name, never as silence",
          "[f53][streaming][q5][faults]") {
    // The window is taken back LATE -- when playback comes near a region that was let go
    // (Q5) -- on the reader's thread, long after the admission door said yes. If Windows
    // refuses the memory then, the stream must fail with a sentence, not play silence
    // that looks like a quiet part of the song.
    TempFolder tmp;
    auto f = writeMarkedFile(tmp.dir.getChildFile("late.wav"), 2.0, {});
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    std::string why;
    auto s = MediaStream::open(formats, f, 0.25, 0, MediaStream::Mode::RealTime, why, /*startParked*/ true);
    REQUIRE(s != nullptr);
    REQUIRE(s->isParked());
    CHECK(s->bytes() == 0);

    CHECK(s->prepareRange(0, 512) == MediaStream::Fetch::Waiting); // playback arrives
    s->endBlock();
    {
        ScopedAllocationFaults refuse(1);                            // ... and the memory is refused
        for (int i = 0; i < 100 && s->service(); ++i) {}             // bounded: a broken service must not hang the suite
    }
    REQUIRE(s->hasFailed());
    INFO(s->failureReason());
    CHECK(s->failureReason() == "Tocco ran out of memory setting up playback of late.wav.");
    CHECK(s->prepareRange(0, 512) == MediaStream::Fetch::Failed);  // failed, not "waiting" forever
    s->endBlock();
    CHECK(s->bytes() == 0);                                         // no half-set-aside window counted
}

TEST_CASE("F53 s4 (Q5): with a cycle on, a region the wrap returns to is ready before the wrap",
          "[f53][streaming][q5]") {
    TempFolder tmp;
    auto f = writeMarkedFile(tmp.dir.getChildFile("wrap.wav"), 4.0, {});
    const int length = static_cast<int>(kSR * 4.0);
    auto engine = q5Engine();
    engine->setCycleRegion(0.0, 16.0);
    engine->setCycleEnabled(true);
    engine->setPlayheadBeats(8.0); // 8 beats before the wrap: beyond the 6-beat horizon
    engine->updateAudioRegions({engineRegion(f, "r", 0.0, 2.0)});
    letTheAudioThreadLetGo(*engine);
    CHECK(streamOf(*engine, "r").isParked());

    // Two beats before the wrap (straight ahead, the region is behind us).
    engine->setPlayheadBeats(14.0);
    engine->serviceMediaStreamsForTesting();
    CHECK_FALSE(streamOf(*engine, "r").isParked());

    // The wrap: the region's first frames at once, and the block after.
    auto wrapped = playBlock(*engine, 0.0);
    CHECK(wrapped[10] == expectedLeft(10, length));
    auto next = playBlock(*engine, 512.0 / 24000.0);
    CHECK(next[0] == expectedLeft(512, length));
    CHECK(engine->getMemoryCounters().streamJumpWaits == 0);
}
