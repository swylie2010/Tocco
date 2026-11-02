/* ---------------------------------------------------------------------------
   F73 -- Capacity with Evidence. Unit proofs for the repairs; the measured
   envelope itself comes from tools/f73_qualify.py on the shipping build.

   WHAT THIS FILE PROVES
   1. A song's 255th track is HEARD (it was silent or refused: the engine stopped
      at 32 strips while a song file may hold 256 tracks).
   2. A strip costs memory only once a track uses it.
   3. Short files past the decoded-audio budget stream instead of decoding whole,
      and still play exactly their own frames (probe 1: 147 one-minute files
      took Tocco to 3.9 GB before the machine ran out).
   4. The callback timer calls a block that took longer than the sound it holds
      LATE, a block that came over twice its period late a GAP, and its p95 is
      true to its stated resolution.
   5. The message-thread watch measures a stall as the delay past the timer's
      own interval, and a change of rate is not a stall.
   6. A 60-minute export reaches its destination (it was refused at 20 min).
   7. A cycle can be set near the end of a 60-minute song (refused past beat 4000).
   8. The device tools refuse by name when there is no device, and a damaged saved
      device file is set aside, not trusted.
   9. REACHABILITY: sixteen streamed regions that wake during real-time playback
      all sound at once, from their first block, through the real read-ahead
      thread. Disabling that thread's planAhead call (MediaStream.cpp,
      MediaStreamService::run) leaves them parked and this case fails.
  10. The shadow-state file is written on its own thread: the newest hand-over
      wins, unchanged text is not rewritten, an unwritable folder is not fatal.
  11. An offline engine (a preview, export or freeze) living on a job thread
      deletes its hosted plugins on the message thread, never its own: deleting
      a VST3 there raced its parameter timer (the sampler E2E's 0xC0000005).
  12. The Undo history keeps itself under a memory budget (two copies of the song
      per step held hundreds of MiB for the 64-track song, even after the agent's
      New Project): oldest steps go first, the newest always stays and still undoes,
      and the size it goes by is checked against what the heap itself says.
  13. A note still sounding when its song closes lets its instrument go (its voice
      was rendered only with its own track, gone, so it never fell silent).
  14. Sampled instruments take their share of the decoded-audio budget: with one
      loaded, fewer song files decode whole and the rest stream.
  15. After a cycle wrap the window refills from the cue's end, not the jump point
      (255 streams went silent at every wrap re-reading what the cue held).

   COST (Rule 28). Case 1 writes two 0.5-s WAVs; case 3 three 1-s WAVs; case 9
   sixteen 2-s WAVs (12 MB) -- all in private temp folders deleted at the end of
   each case. Case 9 paces itself in real time for 5 s. Case 6 renders nothing
   (its destination stops the render at the door). Measured addition: ~7 s.
   --------------------------------------------------------------------------- */

#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>
#include <common/AppPaths.h>
#include <engine/AudioDeviceSettings.h>
#include <engine/AudioEngine.h>
#include <engine/CallbackTiming.h>
#include <engine/DiskRender.h>
#include <engine/MediaStream.h>
#include <engine/MessageThreadWatch.h>
#include <engine/OfflineRenderService.h>
#include <engine/ResourceReport.h>
#include <shadow/ShadowStateWriter.h>
#include <state/CommandVocabulary.h>
#include <state/StateModels.h>
#include <state/UndoStack.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <future>
#include <string>
#include <thread>
#include <tuple>
#include <vector>

#include "TestFixtures.h"
#include "MessageDispatchProof.h"
#include <engine/MockPluginSupport.h>

using namespace MusiqueBox;

namespace {

constexpr double kSR = 48000.0;

struct TempFolder {
    juce::File dir;
    TempFolder() {
        dir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                  .getChildFile("tocco_f73_" + juce::Uuid().toString());
        dir.createDirectory();
    }
    ~TempFolder() { dir.deleteRecursively(); }
};

/** `seconds` of stereo 32-bit float at 48 kHz holding `level` on every frame (left
    and right), or a 1 kHz sine of that peak when `sine`. What is read back is exactly
    what was written, so a mix of these can be predicted by addition. */
juce::File writeLevelFile(const juce::File& file, double seconds, float level, bool sine = false) {
    const int n = static_cast<int>(kSR * seconds);
    juce::AudioBuffer<float> buf(2, n);
    for (int i = 0; i < n; ++i) {
        const float v = sine ? level * std::sin(2.0f * juce::MathConstants<float>::pi * 1000.0f * i / 48000.0f) : level;
        buf.setSample(0, i, v);
        buf.setSample(1, i, v);
    }
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::AudioFormatWriter> w(wav.createWriterFor(new juce::FileOutputStream(file), kSR, 2, 32, {}, 0));
    REQUIRE(w != nullptr);
    REQUIRE(w->writeFromAudioSampleBuffer(buf, 0, n));
    return file;
}

Track audioTrack(const std::string& id, const juce::File& file, double lengthBeats) {
    Track track;
    track.id = id;
    track.name = id;
    track.type = TrackType::Audio;
    Region r;
    r.id = "rgn_" + id;
    r.type = RegionType::Audio;
    r.fileReference = file.getFullPathName().toStdString();
    r.lengthBeats = lengthBeats;
    Take take;
    take.takeId = "take_" + id;
    take.fileReference = r.fileReference;
    r.takes.push_back(take);
    r.activeTakeId = take.takeId;
    track.regions.push_back(r);
    return track;
}

AudioEngine::EngineAudioRegion engineRegion(const juce::File& f, const std::string& id, double startBeat, double lengthBeats) {
    AudioEngine::EngineAudioRegion r;
    r.regionId = id;
    r.filePath = f.getFullPathName().toStdString();
    r.startBeat = startBeat;
    r.lengthBeats = lengthBeats;
    return r;
}

/** The regions on track "" for one block, through the callback's own region renderer. */
float leftAt(AudioEngine& engine, double startBeat, int frame, int n = 512) {
    juce::AudioBuffer<float> out(2, n);
    out.clear();
    engine.renderTrackRegionsForTesting(out, "", startBeat, n);
    return out.getSample(0, frame);
}

void letTheAudioThreadLetGo(AudioEngine& engine) {
    juce::AudioBuffer<float> in(2, 512), out(2, 512);
    in.clear();
    juce::MidiBuffer midi;
    engine.processBlock(in, out, midi);
    engine.reclaimSnapshots();
}

int64_t ticksForMicros(int64_t us) {
    return static_cast<int64_t>(static_cast<double>(us) * juce::Time::getHighResolutionTicksPerSecond() / 1.0e6);
}

} // namespace

TEST_CASE("F73 s1: the 255th track of a song is heard", "[f73][capacity]") {
    TempFolder tmp;
    const auto silent = writeLevelFile(tmp.dir.getChildFile("silent.wav"), 0.5, 0.0f);
    const auto tone = writeLevelFile(tmp.dir.getChildFile("tone.wav"), 0.5, 0.5f, true);
    ProjectState song;
    song.bpm = 120.0;
    song.projectFilePath = tmp.dir.getChildFile("f73.tocco").getFullPathName().toStdString();
    for (int i = 1; i <= 254; ++i) song.tracks.push_back(audioTrack("t" + std::to_string(i), silent, 1.0));
    song.tracks.push_back(audioTrack("t255", tone, 1.0));   // the one a musician would listen for

    OfflineRenderParams params;
    params.endBeat = 1.0;   // half a second at 120 BPM
    params.sampleRate = 48000;
    const auto render = OfflineRenderService::renderToBuffer(song, params);
    INFO(render.errorMessage);
    REQUIRE(render.success);
    // A 0.5-peak sine at unity gain through a centre pan: anything near half its
    // peak is the tone; a track that is not playing leaves exact silence.
    CHECK(render.buffer.getMagnitude(0, 0, render.buffer.getNumSamples()) > 0.25f);
}

TEST_CASE("F73 s1: a strip costs memory only once a track uses it", "[f73][capacity]") {
    auto engine = TestFixtures::makeEngine();
    engine->prepareToPlay(kSR, 512);
    CHECK(engine->getPreparedStripCount() == 0);
    TempFolder tmp;
    const auto f = writeLevelFile(tmp.dir.getChildFile("a.wav"), 0.1, 0.1f);
    ProjectState song;
    song.projectFilePath = tmp.dir.getChildFile("s.tocco").getFullPathName().toStdString();
    for (int i = 0; i < 3; ++i) song.tracks.push_back(audioTrack("t" + std::to_string(i), f, 0.2));
    std::string error;
    REQUIRE(syncEngineTracks(song, *engine, &error));
    CHECK(engine->getPreparedStripCount() == 3);
    // A device restart remakes the strips in use -- and only those.
    engine->prepareToPlay(44100.0, 256);
    CHECK(engine->getPreparedStripCount() == 3);
}

TEST_CASE("F73 s1: a song closed or a track deleted lets go of its sampled instrument", "[f73][capacity]") {
    // Q1 (the 16-track run, 2026-10-24) kept ~270 MB after closing its song: the hosted
    // plugins of a strip no track used were let go, its sampled instrument was not.
    TempFolder tmp;
    writeLevelFile(tmp.dir.getChildFile("tone.wav"), 0.1, 0.2f, true);
    REQUIRE(tmp.dir.getChildFile("inst.sfz").replaceWithText("<region> sample=tone.wav lokey=0 hikey=127 pitch_keycenter=60\n"));
    auto engine = TestFixtures::makeEngine();
    engine->prepareToPlay(kSR, 512);
    ProjectState song;
    song.projectFilePath = tmp.dir.getChildFile("song.tocco").getFullPathName().toStdString();
    for (int i = 0; i < 2; ++i) {
        Track t;
        t.id = "keys" + std::to_string(i);
        t.name = t.id;
        t.type = TrackType::Midi;
        t.sfzPath = tmp.dir.getChildFile("inst.sfz").getFullPathName().toStdString();
        song.tracks.push_back(t);
    }
    std::string error;
    REQUIRE(syncEngineTracks(song, *engine, &error));
    REQUIRE(engine->getLoadedInstrumentCount() == 2);
    // The same instrument on two tracks is ONE decoded copy (Q2: 32 instruments, 3.4 GB).
    const auto* first = engine->firstInstrumentBufferForTest(engine->getMeterIndexForTrack("keys0"));
    REQUIRE(first != nullptr);
    CHECK(first == engine->firstInstrumentBufferForTest(engine->getMeterIndexForTrack("keys1")));
    // An export's engine shares it too, instead of decoding it again beside the song.
    auto exportEngine = TestFixtures::makeEngine();
    exportEngine->prepareToPlay(kSR, 512);
    REQUIRE(syncEngineTracks(song, *exportEngine, &error));
    CHECK(exportEngine->firstInstrumentBufferForTest(exportEngine->getMeterIndexForTrack("keys0")) == first);
    song.tracks.pop_back();                       // a track deleted
    REQUIRE(syncEngineTracks(song, *engine, &error));
    CHECK(engine->getLoadedInstrumentCount() == 1);
    song.tracks.clear();                          // the song closed (a new, empty song)
    REQUIRE(syncEngineTracks(song, *engine, &error));
    CHECK(engine->getLoadedInstrumentCount() == 0);
}

TEST_CASE("F73 s1: short files past the decoded budget stream instead, and play their own frames",
          "[f73][capacity][streaming]") {
    TempFolder tmp;
    // Each 1-s stereo float file is 384,000 bytes decoded. The budget keeps one awake read-ahead
    // window aside (the three regions never overlap). A 0.25-s window at 48 kHz holds a 16,384-frame
    // ring (the next power of two over 12,000), a 4,096-frame read chunk and two 8,192-frame cue
    // slots: 36,864 x 2 channels x 4 bytes = 294,912. 1,100,000 - 294,912 = 805,088 for whole
    // decodes: room for two files (768,000), not three.
    std::vector<juce::File> files;
    for (int i = 0; i < 3; ++i)
        files.push_back(writeLevelFile(tmp.dir.getChildFile("f" + std::to_string(i) + ".wav"), 1.0, 0.1f * (i + 1)));
    auto engine = TestFixtures::makeEngine();
    engine->prepareToPlay(kSR, 512);
    engine->setBpm(120.0);
    engine->setStreamWindowSeconds(0.25);
    engine->setDecodedBudgetBytes(1100000);
    // Three regions one after another, one beat (half a second) each.
    engine->updateAudioRegions({engineRegion(files[0], "r0", 0.0, 1.0), engineRegion(files[1], "r1", 1.0, 1.0),
                                engineRegion(files[2], "r2", 2.0, 1.0)});
    letTheAudioThreadLetGo(*engine);
    const auto c = engine->getMemoryCounters();
    CHECK(c.decodedFiles == 2);
    CHECK(c.streamedFiles == 1);
    CHECK(c.decodedMediaBytes + c.streamWindowBytes <= 1100000u);
    // Every region still plays its own level: 0.1, 0.2, 0.3 (the third through its window).
    for (int i = 0; i < 3; ++i) {
        for (int k = 0; k < 8; ++k) engine->serviceMediaStreamsForTesting();
        CHECK(leftAt(*engine, static_cast<double>(i) + 0.25, 100) == Catch::Approx(0.1f * (i + 1)).margin(1e-6));
    }
}

TEST_CASE("F73 s1: tempo-fitted copies past the derived budget wait on disk, whatever their size",
          "[f73][capacity][stretch]") {
    // The 64-track run (2026-10-24) reached 3.6 GB in its tempo edits: every one-minute region
    // was refitted, each copy under the 64 MiB disk threshold stayed in memory, and copies a
    // song plays stay put past the cache budget. Six regions on six files, each refitted
    // (recorded at 120, played at 100), against a 2 MB budget that holds about two copies.
    TempFolder tmp;
    struct RendersHere {   // reset even when a REQUIRE below fails
        explicit RendersHere(const juce::File& d) { DiskRender::setRootForTesting(d); }
        ~RendersHere() { DiskRender::setRootForTesting({}); }
    } renders(tmp.dir.getChildFile("renders"));
    std::vector<AudioEngine::EngineAudioRegion> regions;
    for (int i = 0; i < 6; ++i) {
        auto r = engineRegion(writeLevelFile(tmp.dir.getChildFile("t" + std::to_string(i) + ".wav"), 2.0, 0.1f, true),
                              "fit" + std::to_string(i), 4.0 * i, 4.0);
        r.loopOriginalBpm = 120.0;
        r.loopBpmPolicy = "applied";
        regions.push_back(r);
    }
    auto engine = TestFixtures::makeEngine();
    engine->prepareToPlay(kSR, 512);
    engine->setStreamingThresholdBytes(0);
    engine->setMediaReadAheadThreadEnabledForTesting(false);
    engine->setPrepareStretchesInBackground(true);   // the shipping path: stretches are jobs
    engine->setDerivedCacheBudgetBytes(2u * 1024u * 1024u);
    engine->setBpm(100.0);                           // the disk threshold stays the shipping 64 MiB
    engine->updateAudioRegions(regions);
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    int ready = 0;
    while (ready < 6 && std::chrono::steady_clock::now() < until) {
        engine->installPreparedTimingRenders();
        ready = 0;
        for (const auto& r : regions) ready += engine->getRegionStretchStatus(r.regionId) == StretchStatus::Ready ? 1 : 0;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    REQUIRE(ready == 6);
    letTheAudioThreadLetGo(*engine);
    const auto c = engine->getMemoryCounters();
    INFO("in memory " << c.derivedCacheBytes + c.heldAfterEvictionBytes << " bytes, regions on disk " << c.diskStretchRegions);
    CHECK(c.diskStretchRegions >= 3);   // until F73: 0 -- all six kept in memory
    CHECK(c.derivedCacheBytes + c.heldAfterEvictionBytes <= 2u * 1024u * 1024u);
}

TEST_CASE("F73 s1: when many regions sound at once, their windows shrink to fit half the budget",
          "[f73][capacity][streaming]") {
    TempFolder tmp;
    const auto f = writeLevelFile(tmp.dir.getChildFile("long.wav"), 4.0, 0.1f);
    std::vector<AudioEngine::EngineAudioRegion> ten;
    for (int i = 0; i < 10; ++i) ten.push_back(engineRegion(f, "r" + std::to_string(i), 0.0, 8.0));
    const auto windowBytesWith = [&](uint64_t budget) {
        auto engine = TestFixtures::makeEngine();
        engine->prepareToPlay(kSR, 512);
        engine->setBpm(120.0);
        engine->setStreamingThresholdBytes(0);
        engine->setDecodedBudgetBytes(budget);
        engine->updateAudioRegions(ten);
        letTheAudioThreadLetGo(*engine);
        for (int k = 0; k < 8; ++k) engine->serviceMediaStreamsForTesting();
        const auto c = engine->getMemoryCounters();
        REQUIRE(c.streamingRegions == 10);
        return c.streamWindowBytes;
    };
    // A 4-s window at 48 kHz stereo: 262,144-frame ring + 16,384 chunk + two 48,000 cues = 2,996,224
    const uint64_t roomy = windowBytesWith(ResourceBudget{}.decodedMediaBytes);
    // In a budget whose half is 20 MB they do not (30 MB); ten 2-s ones (19.5 MB) do.
    const uint64_t tight = windowBytesWith(40000000);
    INFO("ten windows: " << roomy << " bytes with the full budget, " << tight << " with a tight one");
    CHECK(tight <= 40000000u / 2);
    CHECK(tight < roomy);
}

TEST_CASE("F73 s2: the callback timer names late blocks and gaps, each for its own cause", "[f73][timing]") {
    CallbackTiming t;
    const int64_t now = CallbackTiming::now();
    // A 480-sample block at 48 kHz holds 10 ms of sound.
    t.recordBlock(now - ticksForMicros(2000), 480, 48000.0);    // took 2 ms: on time
    CHECK(t.snapshot().lateBlocks == 0);
    t.recordBlock(CallbackTiming::now() - ticksForMicros(15000), 480, 48000.0);  // took 15 ms of 10: late
    auto s = t.snapshot();
    CHECK(s.blocks == 2);
    CHECK(s.lateBlocks == 1);
    CHECK(s.periodMicros == 10000);
    CHECK(s.durationMaxMicros >= 15000);
    // Both starts were backdated, so they lie microseconds apart: no gap between them.
    CHECK(s.gapBlocks == 0);
    std::this_thread::sleep_for(std::chrono::milliseconds(30));   // the device is late to ask
    t.recordBlock(CallbackTiming::now(), 480, 48000.0);
    s = t.snapshot();
    CHECK(s.gapBlocks == 1);
    CHECK(s.lateBlocks == 1);   // being asked late is not Tocco being slow
    CHECK(s.longestIntervalMicros >= 30000);
}

TEST_CASE("F73 s2: the callback timer's p95 is within its stated 50 us", "[f73][timing]") {
    CallbackTiming t;
    t.restartIntervalClock();
    for (int i = 0; i < 95; ++i) t.recordBlock(CallbackTiming::now() - ticksForMicros(1000), 512, 48000.0);
    for (int i = 0; i < 5; ++i) t.recordBlock(CallbackTiming::now() - ticksForMicros(8000), 512, 48000.0);
    const auto s = t.snapshot();
    CHECK(s.bucketMicros == 50);
    // 95 of 100 blocks took 1 ms (plus the few microseconds this loop adds).
    CHECK(s.durationP95Micros >= 1000);
    CHECK(s.durationP95Micros <= 1000 + 2 * 50);
    CHECK(s.durationP99Micros >= 8000);
    CallbackTiming empty;
    CHECK(empty.snapshot().durationP95Micros == -1);   // no blocks = no percentile, never 0
}

TEST_CASE("F73 s2: a message-thread stall is the delay past the timer's own interval", "[f73][timing]") {
    MessageThreadWatch w;
    w.tick(1000.0, 100.0);
    w.tick(1100.0, 100.0);   // on time
    CHECK(w.snapshot().longestStallMs == 0);
    w.tick(1450.0, 100.0);   // 350 ms after the last: busy for 250 ms
    auto s = w.snapshot();
    CHECK(s.longestStallMs == 250);
    CHECK(s.stallsOver100Ms == 1);
    CHECK(s.stallsOver250Ms == 0);
    w.restart();             // the window changed its timer's rate
    w.tick(9000.0, 16.0);    // long after the last tick, but not a stall
    CHECK(w.snapshot().stallsOver100Ms == 1);
    w.tick(9400.0, 16.0);
    CHECK(w.snapshot().stallsOver250Ms == 1);
    CHECK(w.snapshot().longestStallMs == 384);
}

TEST_CASE("F73 s3: a 60-minute song reaches its export destination", "[f73][long_song]") {
    ProjectState song;
    song.bpm = 120.0;
    OfflineRenderParams params;
    params.endBeat = 60.0 * 120.0;   // 7,200 beats = one hour at 120 BPM
    params.sampleRate = 48000;
    int64_t askedFrames = -1;
    RenderSink stopAtTheDoor;
    stopAtTheDoor.begin = [&askedFrames](int64_t frames, int) { askedFrames = frames; return std::string("stopped by the test"); };
    stopAtTheDoor.write = [](const juce::AudioBuffer<float>&, int, int) { return std::string{}; };
    const auto render = OfflineRenderService::renderToSink(song, params, stopAtTheDoor);
    // The length rule let it through; the destination was told the whole hour.
    CHECK(render.errorMessage == "stopped by the test");
    CHECK(askedFrames == 60LL * 60LL * 48000LL);
}

TEST_CASE("F73 s3: an export holds read-ahead windows only for the regions it is rendering",
          "[f73][long_song][streaming]") {
    // Probe 3 (2026-10-24): the hour export of the 1,000-region song opened every region's
    // window at once (+880 MB in a second) and the machine guard stopped it.
    TempFolder tmp;
    const auto f = writeLevelFile(tmp.dir.getChildFile("seq.wav"), 1.0, 0.1f);
    ProjectState song;
    song.bpm = 120.0;
    song.projectFilePath = tmp.dir.getChildFile("seq.tocco").getFullPathName().toStdString();
    Track track = audioTrack("t", f, 2.0);
    for (int k = 1; k < 12; ++k) {   // twelve one-second regions end to end
        Region r = track.regions.front();
        r.id = "rgn_" + std::to_string(k);
        r.startBeat = 2.0 * k;
        r.takes.front().takeId = "take_" + std::to_string(k);
        r.activeTakeId = r.takes.front().takeId;
        track.regions.push_back(r);
    }
    song.tracks.push_back(track);
    const auto savedThreshold = AudioEngine::getStreamingThresholdForNewEngines();
    AudioEngine::setStreamingThresholdForNewEngines(0);   // the export engine streams every file
    const int64_t before = MediaStream::awakeBytesNow();
    int64_t peak = 0;
    RenderSink watch;
    watch.begin = [](int64_t, int) { return std::string{}; };
    watch.write = [&](const juce::AudioBuffer<float>&, int, int) {
        peak = std::max(peak, MediaStream::awakeBytesNow() - before);
        return std::string{};
    };
    OfflineRenderParams params;
    params.endBeat = 24.0;
    params.sampleRate = 48000;
    const auto render = OfflineRenderService::renderToSink(song, params, watch);
    AudioEngine::setStreamingThresholdForNewEngines(savedThreshold);
    INFO(render.errorMessage << " / peak window bytes during the export: " << peak);
    REQUIRE(render.success);
    CHECK(peak > 0);   // the windows were really used
    // At a seam two regions sound in one block: never more than two windows' worth. An
    // export's window is 0.5 s (kExportWindowSeconds): a 32,768-frame ring, an 8,192-frame
    // chunk and two 16,384-frame cues = 589,824 bytes. All twelve used to be held at once
    // (7,077,888 bytes, measured with the parking planted out, 2026-10-24).
    CHECK(peak <= static_cast<int64_t>(2 * MediaStream::awakeBytesFor(0.5, 48000.0, 2)));
}

TEST_CASE("F73 s3: a cycle can be set near the end of a 60-minute song", "[f73][long_song]") {
    ProjectState song;
    song.bpm = 120.0;
    SetCycleRegionCommand nearTheEnd(7000.0, 7100.0);   // minutes 58:20 to 59:10
    INFO(nearTheEnd.getErrorMessage());
    REQUIRE(nearTheEnd.execute(song));
    CHECK(song.loopEnd == 7100.0);
    SetCycleRegionCommand pastTheEnd(0.0, kMaxTimelineBeats + 1.0);
    CHECK_FALSE(pastTheEnd.execute(song));
    CHECK(pastTheEnd.getErrorMessage().find("furthest beat") != std::string::npos);
}

TEST_CASE("F73 s2: the device tools refuse by name when there is no device", "[f73][device]") {
    const auto none = describeAudioDevice(nullptr);
    CHECK_FALSE(none.open);
    CHECK(none.whyNotOpen.find("No sound device") != std::string::npos);
    CHECK(applyAudioDeviceSettings(nullptr, 48000.0, 256).find("No sound device") != std::string::npos);
    const auto v = audioDeviceDescriptionToVar(none);
    CHECK_FALSE(static_cast<bool>(v["open"]));
}

TEST_CASE("F73 s2: a damaged saved device file is set aside, not trusted", "[f73][device]") {
    TempFolder tmp;
    const auto old = toccoApplicationDataDirectory();
    _putenv_s("TOCCO_APP_DATA_ROOT", tmp.dir.getFullPathName().toRawUTF8());
    REQUIRE(audioDeviceStateFile().replaceWithText("<DEVICESETUP this is not finished"));
    CHECK(loadAudioDeviceState() == nullptr);
    CHECK_FALSE(audioDeviceStateFile().existsAsFile());
    CHECK(audioDeviceStateFile().getSiblingFile("audio_device.xml.bad").existsAsFile());
    REQUIRE(audioDeviceStateFile().replaceWithText("<DEVICESETUP deviceType=\"Windows Audio\" audioDeviceRate=\"48000.0\"/>"));
    const auto good = loadAudioDeviceState();
    REQUIRE(good != nullptr);
    CHECK(good->getDoubleAttribute("audioDeviceRate") == 48000.0);
    _putenv_s("TOCCO_APP_DATA_ROOT", old.getFullPathName().toRawUTF8());
}

TEST_CASE("F73 s2: sixteen streamed regions woken in real-time playback all sound from their first block",
          "[f73][streaming][reachability]") {
    TempFolder tmp;
    auto engine = TestFixtures::makeEngine();
    engine->prepareToPlay(kSR, 512);
    engine->setStreamingThresholdBytes(0);   // every file streams, as the 255-track song's do
    engine->setBpm(120.0);
    std::vector<AudioEngine::EngineAudioRegion> regions;
    double expected = 0.0;
    for (int i = 0; i < 16; ++i) {
        const float level = 0.01f * static_cast<float>(i + 1);
        expected += level;
        // Each starts at beat 8 (4 s in): past the 3-s wake horizon, so it opens parked.
        regions.push_back(engineRegion(writeLevelFile(tmp.dir.getChildFile("s" + std::to_string(i) + ".wav"), 2.0, level),
                                       "r" + std::to_string(i), 8.0, 2.0));
    }
    engine->updateAudioRegions(regions);
    letTheAudioThreadLetGo(*engine);

    // Five seconds of playback at real-time pace; only the REAL read-ahead thread runs.
    const double beatsPerBlock = 512.0 / 24000.0;
    int wrongInside = 0, blocksInside = 0;
    for (int b = 0; b * beatsPerBlock < 10.0 - beatsPerBlock; ++b) {
        const double beat = b * beatsPerBlock;
        engine->setPlayheadBeats(beat);
        const float got = leftAt(*engine, beat, 511);
        if (beat >= 8.0) {
            ++blocksInside;
            if (std::abs(got - static_cast<float>(expected)) > 1e-4f) ++wrongInside;
        }
        std::this_thread::sleep_for(std::chrono::microseconds(10667));
    }
    const auto c = engine->getMemoryCounters();
    INFO("blocks inside the regions: " << blocksInside << ", wrong: " << wrongInside
         << ", jump waits: " << c.streamJumpWaits << ", fell behind: " << c.streamFellBehind);
    CHECK(blocksInside > 80);
    CHECK(wrongInside == 0);
    CHECK(c.streamJumpWaits == 0);
    CHECK(c.streamFellBehind == 0);
}

// 10. The shadow-state file is written off the window's thread (final-2: every 7th mute waited
//     ~280 ms behind making that text). The writer keeps only the newest hand-over, rewrites the
//     file only when its text changed, and a folder it cannot write to is logged, not fatal.
namespace {
ShadowStateInputs shadowInputs(const juce::File& liveDir, double bpm) {
    ShadowStateInputs in;
    in.project.bpm = bpm;
    in.liveDir = liveDir;
    return in;
}
double shadowFileBpm(const juce::File& liveDir) {
    const auto parsed = juce::JSON::parse(liveDir.getChildFile("shadow_state.json").loadFileAsString());
    return static_cast<double>(parsed["project_metadata"]["bpm"]);
}
} // namespace

TEST_CASE("F73 s2: the shadow-state file is written on its own thread, newest copy wins", "[f73][shadow]") {
    TempFolder tmp;
    const auto live = tmp.dir.getChildFile(".live");
    REQUIRE(live.createDirectory());
    ShadowStateWriter writer;
    writer.submit(shadowInputs(live, 97.0));
    REQUIRE(writer.waitUntilIdleForTest(5000));
    CHECK(writer.writesCompleted() == 1);
    CHECK(shadowFileBpm(live) == 97.0);

    // The same text again is not rewritten.
    writer.submit(shadowInputs(live, 97.0));
    REQUIRE(writer.waitUntilIdleForTest(5000));
    CHECK(writer.writesCompleted() == 1);

    // Several hand-overs in a row: the file ends with the LAST one.
    for (double bpm : {101.0, 102.0, 103.0}) writer.submit(shadowInputs(live, bpm));
    REQUIRE(writer.waitUntilIdleForTest(5000));
    INFO("last failure: " << writer.lastFailure());
    CHECK(shadowFileBpm(live) == 103.0);
    CHECK(writer.writesCompleted() >= 2);
    CHECK(writer.writesCompleted() <= 4);
    CHECK_FALSE(live.getChildFile("shadow_state.tmp").existsAsFile());
}

TEST_CASE("F73 s2: a reader holding the shadow-state file only delays the write", "[f73][shadow]") {
    TempFolder tmp;
    const auto live = tmp.dir.getChildFile(".live");
    REQUIRE(live.createDirectory());
    ShadowStateWriter writer;
    writer.submit(shadowInputs(live, 97.0));
    REQUIRE(writer.waitUntilIdleForTest(5000));
    REQUIRE(shadowFileBpm(live) == 97.0);

    // A reader (an agent, a virus scanner) has the file open; Windows refuses to replace
    // it until the reader lets go, 60 ms later -- inside the writer's retries.
    auto reader = std::make_unique<juce::FileInputStream>(live.getChildFile("shadow_state.json"));
    REQUIRE(reader->openedOk());
    writer.submit(shadowInputs(live, 98.0));
    std::this_thread::sleep_for(std::chrono::milliseconds(60));
    reader.reset();
    REQUIRE(writer.waitUntilIdleForTest(5000));
    INFO("last failure: " << writer.lastFailure());
    CHECK(shadowFileBpm(live) == 98.0);
    CHECK(writer.writesCompleted() == 2);
}

TEST_CASE("F73 s2: a shadow-state folder that cannot be written is not fatal", "[f73][shadow]") {
    TempFolder tmp;
    const auto notAFolder = tmp.dir.getChildFile("plain.txt");
    REQUIRE(notAFolder.replaceWithText("a file where a folder should be"));
    ShadowStateWriter writer;
    writer.submit(shadowInputs(notAFolder, 90.0));
    REQUIRE(writer.waitUntilIdleForTest(5000));
    CHECK(writer.writesCompleted() == 0);
    // ...and the next good folder still gets its file.
    const auto live = tmp.dir.getChildFile(".live");
    REQUIRE(live.createDirectory());
    writer.submit(shadowInputs(live, 90.0));
    REQUIRE(writer.waitUntilIdleForTest(5000));
    INFO("last failure: " << writer.lastFailure());
    CHECK(writer.writesCompleted() == 1);
}

// 11. A VST3 instance flushes parameter changes from a timer on the message thread; an
//     offline engine on a job thread deleted its instances there, and the destructor ran
//     while the timer was inside the flush (dump: render job in ~VST3PluginInstanceHeadless,
//     message thread in EditControllerParameterDispatcher::flush into sfizz). The delete
//     now goes to the message thread. A fake plugin records where it was destroyed.
TEST_CASE("F73: an offline engine on a job thread deletes its plugins on the message thread", "[f73][plugins][threads]") {
    if (!MockPlugins::enabled()) {
        SUCCEED("Mock plugins disabled in this build variant");
        return;
    }
    REQUIRE(juce::MessageManager::existsAndIsCurrentThread());
    MockPlugins::resetLastDestroyed();
    bool loaded = false;
    auto job = std::async(std::launch::async, [&loaded] {
        auto engine = std::make_unique<AudioEngine>();
        engine->mIsOffline = true;
        engine->prepareToPlay(44100.0, 512);
        MockPlugins::registerAll(engine->mKnownPluginList);
        AudioEngine::EngineTrackInfo track;
        track.id = "t";
        track.type = TrackType::Audio;
        track.meterIndex = 0;
        InsertEffect fx;
        fx.id = "1";
        fx.type = EffectType::VstPlugin;
        fx.pluginName = "Mock EQ";
        fx.pluginPath = "Mock EQ_mock_identifier";
        track.inserts.push_back(fx);
        engine->updateTracks({track});
        engine->syncHostedPlugins({track});
        juce::AudioBuffer<float> in(2, 512), out(2, 512);
        juce::MidiBuffer midi;
        in.clear();
        engine->processBlock(in, out, midi);   // installs the instance, as a render does
        loaded = engine->isPluginMirrorLoaded("t", "1");
        engine.reset();                        // a finished render: the job thread lets go
    });
    REQUIRE(job.wait_for(std::chrono::seconds(30)) == std::future_status::ready);
    REQUIRE(loaded);
    // Not deleted on the job thread: the delete waits for the message thread...
    CHECK(MockPlugins::lastDestroyedOnMessageThread() == -1);
    const auto deadline = juce::Time::getMillisecondCounter() + 2000;
    while (MockPlugins::lastDestroyedOnMessageThread() == -1 && juce::Time::getMillisecondCounter() < deadline)
        pumpProofMessages(10);
    // ...and happens there, promptly.
    CHECK(MockPlugins::lastDestroyedOnMessageThread() == 1);
}

// 12. The Undo history's memory budget.
namespace {
struct SetBpmForTest : Command {
    explicit SetBpmForTest(double bpm) : mBpm(bpm) {}
    bool execute(ProjectState& project) override { project.bpm = mBpm; return true; }
    bool undo(ProjectState&) override { return true; }   // Undo restores the step's copy
    std::string getName() const override { return "Set BPM (test)"; }
    double mBpm;
};

/** A song shaped like the qualification songs: many regions, each with notes. */
ProjectState songWithRegions(int regions) {
    ProjectState song;
    Track track;
    track.id = "t";
    for (int r = 0; r < regions; ++r) {
        Region region;
        region.id = "region_with_a_long_enough_id_" + std::to_string(r);
        region.fileReference = "media/a_recording_with_a_typical_file_name_" + std::to_string(r) + ".wav";
        for (int n = 0; n < 16; ++n) region.midiNotes.push_back(MidiNote{"note_id_long_enough_" + std::to_string(n), 60 + n});
        track.regions.push_back(std::move(region));
    }
    song.tracks.push_back(std::move(track));
    return song;
}
} // namespace

TEST_CASE("F73: the Undo history keeps under its memory budget, oldest first, newest kept", "[f73][undo]") {
    ProjectState song = songWithRegions(400);
    UndoStack stack(100);
    REQUIRE(stack.executeCommand(std::make_unique<SetBpmForTest>(100.0), song));
    const size_t oneStep = stack.approxHistoryBytes();
    REQUIRE(oneStep > 0);
    stack.setMemoryBudgetBytes(oneStep * 5);
    for (int i = 1; i <= 20; ++i) REQUIRE(stack.executeCommand(std::make_unique<SetBpmForTest>(100.0 + i), song));
    INFO("one step ~" << oneStep << " bytes; history " << stack.approxHistoryBytes() << " in " << stack.getUndoSize() << " steps");
    CHECK(stack.getUndoSize() == 5);
    CHECK(stack.approxHistoryBytes() <= oneStep * 5);
    // The newest steps are the ones kept, and they still undo.
    REQUIRE(stack.undo(song));
    CHECK(song.bpm == 119.0);

    // However big the song, the newest step stays.
    stack.setMemoryBudgetBytes(1);
    REQUIRE(stack.executeCommand(std::make_unique<SetBpmForTest>(130.0), song));
    CHECK(stack.getUndoSize() == 1);
    REQUIRE(stack.undo(song));
    CHECK(song.bpm == 119.0);
}

TEST_CASE("F73: the Undo size estimate agrees with the heap and errs low", "[f73][undo]") {
    const ProjectState song = songWithRegions(400);
    ProjectState working = song;
    UndoStack stack(100);
    REQUIRE(stack.executeCommand(std::make_unique<SetBpmForTest>(100.0), working));
    const double estimatePerCopy = stack.approxHistoryBytes() / 2.0;   // a step holds two copies

    const auto before = measureProcessMemory().heapAllocated;
    REQUIRE(before.has_value());
    std::vector<ProjectState> copies(20, song);
    const auto after = measureProcessMemory().heapAllocated;
    REQUIRE(after.has_value());
    const double actualPerCopy = (static_cast<double>(*after) - static_cast<double>(*before)) / copies.size();
    INFO("estimate " << estimatePerCopy << " bytes a copy; the heap says " << actualPerCopy);
    CHECK(estimatePerCopy <= actualPerCopy * 1.1);   // errs low (the budget is, if anything, generous)
    CHECK(estimatePerCopy >= actualPerCopy * 0.4);   // and is not so low that the budget means nothing
}

// 13. A note still sounding when its song closed kept its instrument alive: its voice is
//     only rendered with its own track, which was gone, so it never fell silent
//     (~575 MiB after closing the 64-track qualification song, 0 instruments loaded).
TEST_CASE("F73: a note sounding when its song closes lets its instrument go", "[f73][capacity][voices]") {
    TempFolder tmp;
    writeLevelFile(tmp.dir.getChildFile("tone.wav"), 1.0, 0.2f, true);
    REQUIRE(tmp.dir.getChildFile("inst.sfz").replaceWithText("<region> sample=tone.wav lokey=0 hikey=127 pitch_keycenter=60\n"));
    auto engine = TestFixtures::makeEngine();
    engine->prepareToPlay(kSR, 512);
    ProjectState song;
    song.bpm = 120.0;
    song.projectFilePath = tmp.dir.getChildFile("song.tocco").getFullPathName().toStdString();
    Track keys;
    keys.id = "keys";
    keys.name = "keys";
    keys.type = TrackType::Midi;
    keys.sfzPath = tmp.dir.getChildFile("inst.sfz").getFullPathName().toStdString();
    Region held;
    held.id = "held";
    held.type = RegionType::Midi;
    held.lengthBeats = 64.0;
    held.midiNotes.push_back(MidiNote{"n1", 60, 0.0, 64.0, 0.8f});   // held far past the close
    keys.regions.push_back(held);
    song.tracks.push_back(keys);
    std::string error;
    REQUIRE(syncEngineTracks(song, *engine, &error));
    syncEngineMidiNotes(song, *engine);

    juce::AudioBuffer<float> in(2, 512), out(2, 512);
    juce::MidiBuffer midi;
    in.clear();
    engine->setPlayheadBeats(0.0);
    engine->setPlaying(true);
    float heard = 0.0f;
    for (int b = 0; b < 8; ++b) {
        engine->processBlock(in, out, midi);
        heard = std::max(heard, out.getMagnitude(0, 0, 512));
    }
    REQUIRE(heard > 0.01f);   // the note is sounding

    song.tracks.clear();      // the song closed mid-note (a new, empty song)
    REQUIRE(syncEngineTracks(song, *engine, &error));
    syncEngineMidiNotes(song, *engine);
    for (int b = 0; b < 4; ++b) engine->processBlock(in, out, midi);
    engine->reclaimSnapshots();
    CHECK(engine->getLoadedInstrumentCount() == 0);
    CHECK(engine->getRetiredInstrumentCount() == 0);   // freed, not held by a voice nobody renders
}

// 14. Sampled instruments are decoded audio held whole, so they take their share of the
//     decoded-audio budget (the 64-track song: 617 MiB of instruments beside up to 768 MiB of
//     whole decodes, 2.07 GB). Same three files and budget as the case above, which fit two
//     whole decodes; with an instrument loaded, one fits and the others stream.
TEST_CASE("F73 s1: sampled instruments take their share of the decoded-audio budget", "[f73][capacity][streaming]") {
    TempFolder tmp;
    std::vector<juce::File> files;
    for (int i = 0; i < 3; ++i)
        files.push_back(writeLevelFile(tmp.dir.getChildFile("f" + std::to_string(i) + ".wav"), 1.0, 0.1f * (i + 1)));
    writeLevelFile(tmp.dir.getChildFile("tone.wav"), 0.5, 0.2f, true);
    REQUIRE(tmp.dir.getChildFile("inst.sfz").replaceWithText("<region> sample=tone.wav lokey=0 hikey=127 pitch_keycenter=60\n"));
    auto engine = TestFixtures::makeEngine();
    engine->prepareToPlay(kSR, 512);
    engine->setBpm(120.0);
    engine->setStreamWindowSeconds(0.25);
    engine->setDecodedBudgetBytes(1100000);
    ProjectState song;
    song.projectFilePath = tmp.dir.getChildFile("song.tocco").getFullPathName().toStdString();
    Track keys;
    keys.id = "keys";
    keys.name = "keys";
    keys.type = TrackType::Midi;
    keys.sfzPath = tmp.dir.getChildFile("inst.sfz").getFullPathName().toStdString();
    song.tracks.push_back(keys);
    std::string error;
    REQUIRE(syncEngineTracks(song, *engine, &error));
    const uint64_t instrument = engine->heldInstrumentBytes();
    INFO("instrument recordings: " << instrument << " bytes");
    // 805,088 bytes are left for whole decodes after the window (see the case above); the
    // instrument must take enough of it that two 384,000-byte files no longer fit.
    REQUIRE(instrument > 805088u - 768000u);
    REQUIRE(instrument <= 805088u - 384000u);
    engine->updateAudioRegions({engineRegion(files[0], "r0", 0.0, 1.0), engineRegion(files[1], "r1", 1.0, 1.0),
                                engineRegion(files[2], "r2", 2.0, 1.0)});
    letTheAudioThreadLetGo(*engine);
    const auto c = engine->getMemoryCounters();
    CHECK(c.decodedFiles == 1);
    CHECK(c.streamedFiles == 2);
    // The rule itself: whole decodes and instruments share what the window reserve leaves.
    // (Both streamed regions start within 1.5 s, so both windows are awake here; the budget
    // reserves windows for the regions sounding at once, not for every awake one.)
    CHECK(c.decodedMediaBytes + instrument <= 805088u);
}

// 15. After a jump to the cue point (a cycle wrap) the window starts near the cue's END:
//     the cue already holds the first second. Starting it AT the jump made the reader read
//     that second again first; with 255 streams every wrap went silent (final-3: 57,713
//     blocks behind the disk, a minute apart). ONE read (16,384 frames) after the jump must be
//     enough for the block that runs off the cue's end: from 39,808 it reaches 56,192; from
//     the jump point it would reach 16,384, short of 48,000.
namespace {
juce::File writeRampFile(const juce::File& file, int frames) {
    juce::AudioBuffer<float> ramp(1, frames);
    for (int i = 0; i < frames; ++i) ramp.setSample(0, i, static_cast<float>(i) / 200000.0f);
    juce::WavAudioFormat wav;
    file.deleteFile();
    std::unique_ptr<juce::FileOutputStream> out(file.createOutputStream());
    std::unique_ptr<juce::AudioFormatWriter> writer(wav.createWriterFor(out.get(), kSR, 1, 32, {}, 0));
    if (writer) { out.release(); writer->writeFromAudioSampleBuffer(ramp, 0, frames); }
    return file;
}
} // namespace

TEST_CASE("F73: after a cycle wrap the window refills from the cue's end, not the jump", "[f73][streaming][cue]") {
    TempFolder tmp;
    const auto file = writeRampFile(tmp.dir.getChildFile("ramp.wav"), 3 * static_cast<int>(kSR));
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    std::string why;
    auto stream = MediaStream::open(formats, file, 2.0, 0, MediaStream::Mode::RealTime, why);
    REQUIRE(stream != nullptr);
    stream->setCuePoint(0);
    for (int i = 0; i < 200 && stream->service(); ++i) {}   // window and cue filled
    auto block = [&](int64_t first) {
        const auto fetch = stream->prepareRange(first, first + 480);
        const float a = fetch == MediaStream::Fetch::Ready ? stream->sampleAt(0, first + 100) : -1.0f;
        const float b = fetch == MediaStream::Fetch::Ready ? stream->sampleAt(0, first + 379) : -1.0f;
        stream->endBlock();
        return std::make_tuple(fetch, a, b);
    };
    auto ramp = [](int64_t frame) { return static_cast<float>(frame) / 200000.0f; };
    // Playing two seconds in...
    REQUIRE(std::get<0>(block(96000)) == MediaStream::Fetch::Ready);
    // ...the cycle wraps to the cue point: it plays at once, from the cue.
    auto [jump, j1, j2] = block(0);
    REQUIRE(jump == MediaStream::Fetch::Ready);
    CHECK(j1 == Catch::Approx(ramp(100)).margin(1e-6));
    CHECK(j2 == Catch::Approx(ramp(379)).margin(1e-6));
    REQUIRE(stream->service());                       // the reader answers the jump
    REQUIRE(stream->service());                       // and reads ONE chunk
    // Still inside the cue: served from it, right samples.
    auto [inside, i1, i2] = block(20000);
    REQUIRE(inside == MediaStream::Fetch::Ready);
    CHECK(i1 == Catch::Approx(ramp(20100)).margin(1e-6));
    // The block that runs off the cue's end (the cue holds 48,000 frames) is whole in the window.
    auto [straddle, s1, s2] = block(47800);
    REQUIRE(straddle == MediaStream::Fetch::Ready);
    CHECK(s1 == Catch::Approx(ramp(47900)).margin(1e-6));
    CHECK(s2 == Catch::Approx(ramp(48179)).margin(1e-6));
}
