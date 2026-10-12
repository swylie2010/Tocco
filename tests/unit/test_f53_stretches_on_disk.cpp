/* ---------------------------------------------------------------------------
   F53 s4 -- Room for the Song: a finished tempo stretch waits on disk, not in RAM.

   WHY. The qualification run (notes 4.5 item 1) found eight 5-minute stretched
   clips holding 751 MB -- the largest engine item left once long files stream.
   Sowily decided 2026-09-30: keep them on disk while the song is open, delete after.

   WHAT THIS FILE PROVES.
   1. A long stretch is written to disk and played through a read-ahead window;
      nothing of it stays in memory, and it sounds EXACTLY like the stretch held
      in memory (a reference engine, compared block for block, non-silent).
   2. Its file is deleted once nothing plays it -- when the region goes, and when
      the engine goes -- so a closed song leaves nothing on the drive.
   3. An export borrows the stretch on disk (no second stretch) and sounds exactly
      like an export made alone.
   4. A stretch that cannot be kept on disk (the drive nearly full) plays from
      memory as before, and the memory report says why.
   5. A folder left by a Tocco that is no longer running is swept; a running
      one's is not; nothing that is not Tocco's own folder is touched.

   COST (Rule 28). Every file goes to a private temp folder deleted at the end of
   each case (tests must not fill his disk: 2026-09-28): 4-second 48 kHz WAVs and
   their stretches, < 8 MB in all. Stretches are made on the job worker; each
   wait has a clock deadline (Rule 23). Measured addition: a few seconds.
   --------------------------------------------------------------------------- */

#include <catch2/catch_test_macros.hpp>
#include <engine/AudioEngine.h>
#include <engine/DiskRender.h>
#include <engine/MediaStream.h>
#include <engine/OfflineRenderService.h>
#include <engine/ResourceReport.h>
#include <engine/SharedMediaShelf.h>
#include <state/CommandVocabulary.h>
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

/** A private folder for the audio AND for every render written while it lives. */
struct PrivateRenders {
    juce::File dir;
    PrivateRenders() {
        dir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                  .getChildFile("tocco_f53_disk_" + juce::Uuid().toString());
        dir.createDirectory();
        DiskRender::setRootForTesting(dir.getChildFile("renders"));
    }
    ~PrivateRenders() {
        DiskRender::setRootForTesting({});
        DiskRender::setFreeSpaceForTesting(-1);
        dir.deleteRecursively();
    }
    int rendersOnDisk() const {
        return static_cast<int>(dir.getChildFile("renders").findChildFiles(juce::File::findFiles, true, "*.wav").size());
    }
};

/** A 220 Hz tone: a stretcher flattens near-DC to silence, and two silences match. */
juce::File writeTone(const juce::File& file, double seconds) {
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

AudioEngine::EngineAudioRegion engineRegion(const juce::File& f, const std::string& id, double startBeat,
                                            double lengthBeats) {
    AudioEngine::EngineAudioRegion r;
    r.regionId = id;
    r.trackId = "";
    r.filePath = f.getFullPathName().toStdString();
    r.startBeat = startBeat;
    r.lengthBeats = lengthBeats;
    return r;
}

/** Recorded at 120, played at the song's 100: a stretch. */
AudioEngine::EngineAudioRegion fittedRegion(const juce::File& f) {
    auto r = engineRegion(f, "fitted", 8.0, 4.0);
    r.loopOriginalBpm = 120.0;
    r.loopBpmPolicy = "applied";
    return r;
}

std::unique_ptr<AudioEngine> engineThatKeepsStretchesOnDisk() {
    auto engine = makeEngine();
    engine->prepareToPlay(kSR, 512);
    engine->setStreamingThresholdBytes(0);
    engine->setMediaReadAheadThreadEnabledForTesting(false); // the test fills windows itself
    engine->setPrepareStretchesInBackground(true);           // the shipping path: stretches are jobs
    engine->setDiskRenderThresholdBytes(0);                  // shipping: 64 MiB; these stretches are ~1 MB
    engine->setBpm(100.0);
    return engine;
}

bool stretchMadeWithin(AudioEngine& engine, const std::string& regionId, std::chrono::seconds limit) {
    const auto until = std::chrono::steady_clock::now() + limit;
    while (std::chrono::steady_clock::now() < until) {
        engine.installPreparedTimingRenders();
        if (engine.getRegionStretchStatus(regionId) == StretchStatus::Ready) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return false;
}

std::vector<float> playBlock(AudioEngine& engine, double startBeat, int n = 512) {
    juce::AudioBuffer<float> out(2, n);
    out.clear();
    engine.renderTrackRegionsForTesting(out, "", startBeat, n);
    return std::vector<float>(out.getReadPointer(0), out.getReadPointer(0) + n);
}

/** A block from a window that must first move there: the first ask is a jump (silence
    while the window refills), the reader fills it, the second ask plays. */
std::vector<float> playBlockAfterSeek(AudioEngine& engine, double startBeat) {
    playBlock(engine, startBeat);
    engine.serviceMediaStreamsForTesting();
    return playBlock(engine, startBeat);
}

void letTheAudioThreadLetGo(AudioEngine& engine) {
    juce::AudioBuffer<float> in(2, 512), out(2, 512);
    in.clear();
    juce::MidiBuffer midi;
    engine.processBlock(in, out, midi);
    engine.reclaimSnapshots();
}

float peak(const std::vector<float>& v) {
    float p = 0.0f;
    for (float x : v) p = std::max(p, std::abs(x));
    return p;
}

} // namespace

TEST_CASE("F53 s4: a long stretch waits on disk, plays through a window, and sounds exactly the same",
          "[f53][stretch][disk]") {
    PrivateRenders tmp;
    const auto f = writeTone(tmp.dir.getChildFile("long.wav"), 4.0);
    const std::vector<AudioEngine::EngineAudioRegion> song{engineRegion(f, "plain", 0.0, 4.0), fittedRegion(f)};
    // The reference: an engine that holds the stretch in memory (the shipping threshold
    // keeps a ~1 MB stretch there) and makes it on the spot. Heard FIRST and let go --
    // alive, it would lend its stretch to the engine under test through the shared
    // shelf (my first version compared the engine with itself that way).
    const std::vector<double> kBeats{8.0, 9.75, 11.5};
    std::vector<std::vector<float>> expected;
    {
        auto reference = makeEngine();
        reference->prepareToPlay(kSR, 512);
        reference->setBpm(100.0);
        reference->updateAudioRegions(song);
        REQUIRE(reference->getRegionPreparedBuffer("fitted") != nullptr);
        letTheAudioThreadLetGo(*reference);
        for (double beat : kBeats) expected.push_back(playBlock(*reference, beat));
    }
    const int64_t rendersBefore = DiskRender::liveCount();
    auto engine = engineThatKeepsStretchesOnDisk();

    engine->updateAudioRegions(song);
    REQUIRE(stretchMadeWithin(*engine, "fitted", std::chrono::seconds(20)));
    engine->updateAudioRegions(song);
    letTheAudioThreadLetGo(*engine);

    CHECK(engine->getRegionPreparedBuffer("fitted") == nullptr); // nothing of it in memory
    auto c = engine->getMemoryCounters();
    CHECK(c.derivedCacheBytes == 0);
    CHECK(c.heldAfterEvictionBytes == 0);
    CHECK(c.decodedFiles == 0);
    CHECK(c.derivedOnDiskEntries == 1);
    CHECK(c.derivedOnDiskBytes > 0);
    CHECK(c.diskStretchRegions == 1);
    CHECK(c.streamingRegions == 1); // the plain region's window onto the file itself
    CHECK(c.diskRenderFailures == 0);
    CHECK(DiskRender::liveCount() == rendersBefore + 1);
    CHECK(tmp.rendersOnDisk() == 1);

    for (size_t i = 0; i < kBeats.size(); ++i) {
        CHECK(peak(expected[i]) > 0.1f); // not a silent comparison
        CHECK(playBlockAfterSeek(*engine, kBeats[i]) == expected[i]);
    }

    SECTION("its file is deleted once the region goes") {
        engine->updateAudioRegions({});
        letTheAudioThreadLetGo(*engine);
        CHECK(engine->getMemoryCounters().derivedOnDiskEntries == 0);
        CHECK(DiskRender::liveCount() == rendersBefore);
        CHECK(tmp.rendersOnDisk() == 0);
    }
    SECTION("its file is deleted when the engine goes") {
        engine.reset();
        CHECK(DiskRender::liveCount() == rendersBefore);
        CHECK(tmp.rendersOnDisk() == 0);
    }
}

TEST_CASE("F53 s4: an export borrows the stretch on disk and sounds like an export made alone",
          "[f53][stretch][disk][export]") {
    PrivateRenders tmp;
    const auto f = writeTone(tmp.dir.getChildFile("song.wav"), 4.0);
    ProjectState song;
    song.bpm = 100.0;
    song.projectFilePath = tmp.dir.getChildFile("disk.tocco").getFullPathName().toStdString();
    Track track;
    track.id = "trk_disk";
    track.name = "Disk";
    track.type = TrackType::Audio;
    Region region;
    region.id = "rgn_disk";
    region.type = RegionType::Audio;
    region.startBeat = 0.0;
    region.lengthBeats = 8.0;
    region.loopOriginalBpm = 120.0;
    region.fileReference = f.getFullPathName().toStdString();
    Take take;
    take.takeId = "take_disk";
    take.fileReference = region.fileReference;
    region.takes.push_back(take);
    region.activeTakeId = take.takeId;
    track.regions.push_back(region);
    song.tracks.push_back(track);
    OfflineRenderParams params;
    params.startBeat = 0.0;
    params.endBeat = 8.0;
    params.sampleRate = static_cast<int>(kSR);

    const auto alone = OfflineRenderService::renderToBuffer(song, params);
    REQUIRE(alone.success);
    REQUIRE(alone.peakMagnitude > 0.1f);

    auto live = makeEngine(); // made on the spot (no background), then kept on disk
    live->prepareToPlay(kSR, 512);
    live->setDiskRenderThresholdBytes(0);
    live->syncProjectGlobalState(song);
    std::string why;
    REQUIRE(syncEngineTracks(song, *live, &why));
    REQUIRE(live->getMemoryCounters().derivedOnDiskEntries == 1);

    auto& shelf = SharedMediaShelf::instance();
    shelf.resetHitsForTesting();
    const auto streamsBefore = MediaStream::openedCount();
    const auto shared = OfflineRenderService::renderToBuffer(song, params);
    REQUIRE(shared.success);
    CHECK(shelf.hitsForTesting() >= 2);                    // the file AND the stretch on disk
    CHECK(MediaStream::openedCount() > streamsBefore);     // the export read the stretch through a window
    REQUIRE(shared.buffer.getNumSamples() == alone.buffer.getNumSamples());
    bool same = true;
    for (int ch = 0; ch < shared.buffer.getNumChannels() && same; ++ch)
        for (int i = 0; i < shared.buffer.getNumSamples() && same; ++i)
            same = shared.buffer.getSample(ch, i) == alone.buffer.getSample(ch, i);
    CHECK(same);
}

TEST_CASE("F53 s4: a stretch that cannot wait on disk plays from memory and says why",
          "[f53][stretch][disk]") {
    PrivateRenders tmp;
    DiskRender::setFreeSpaceForTesting(1024 * 1024); // 1 MB free: under the 2 GiB reserve
    const auto f = writeTone(tmp.dir.getChildFile("long.wav"), 4.0);
    auto engine = engineThatKeepsStretchesOnDisk();
    const std::vector<AudioEngine::EngineAudioRegion> song{fittedRegion(f)};

    engine->updateAudioRegions(song);
    REQUIRE(stretchMadeWithin(*engine, "fitted", std::chrono::seconds(20)));
    engine->updateAudioRegions(song);

    CHECK(engine->getRegionPreparedBuffer("fitted") != nullptr); // it still plays -- from memory
    const auto c = engine->getMemoryCounters();
    CHECK(c.derivedOnDiskEntries == 0);
    CHECK(c.diskRenderFailures == 1);
    CHECK(c.lastDiskRenderFailure.find("free space") != std::string::npos);
    CHECK(tmp.rendersOnDisk() == 0);
    ResourceReport report;
    report.engine = c;
    CHECK(resourceReportForPerson(report).find("free space") != std::string::npos);
}

TEST_CASE("F53 s4: leftovers of a Tocco that stopped are swept; a running one's are kept",
          "[f53][stretch][disk]") {
    PrivateRenders tmp;
    const auto root = DiskRender::root();
    auto leave = [&](const juce::String& folder, const juce::String& name) {
        auto file = root.getChildFile(folder).getChildFile(name);
        file.getParentDirectory().createDirectory();
        file.replaceWithText("x");
        return file;
    };
    // 4294967290 is not a multiple of 4, so it is never a Windows process id: stopped.
    const auto crashed = leave("4294967290", "stretch_a.wav");
    const auto system = leave("4", "stretch_b.wav"); // the System process: running, not ours to open
    const auto mine = leave(DiskRender::folder().getFileName(), "stretch_c.wav");
    const auto notOurs = leave("photos", "stretch_d.wav"); // not a folder Tocco makes

    CHECK(DiskRender::sweepLeftovers() == 1);
    CHECK_FALSE(crashed.exists());
    CHECK_FALSE(crashed.getParentDirectory().exists());
    CHECK(system.exists());
    CHECK(mine.exists());
    CHECK(notOurs.exists());
}

TEST_CASE("F53 s4: a long file is never decoded whole to make its stretch; the preview streams meanwhile",
          "[f53][stretch][disk][from-disk]") {
    // Run 14 (notes 4.6 item 1): seven 5-minute files, 769 MB, were decoded whole for
    // ~25 s so their stretches could be made -- and again at every reopen. The job now
    // reads only its region's piece from disk. The clip starts 0.75 beat in: half a
    // 220 Hz period, so a piece read from the wrong place would not match.
    PrivateRenders tmp;
    const auto f = writeTone(tmp.dir.getChildFile("long.wav"), 4.0);
    auto fitted = fittedRegion(f);
    fitted.clipStartBeat = 0.75;
    const std::vector<AudioEngine::EngineAudioRegion> song{fitted};

    // The reference holds the whole file (the shipping threshold decodes 4 s), heard
    // first and let go so it lends nothing through the shared shelf.
    std::vector<float> previewExpected, previewLater, stretchExpected;
    {
        auto reference = makeEngine();
        reference->prepareToPlay(kSR, 512);
        reference->setPrepareStretchesInBackground(true);
        reference->setBpm(100.0);
        reference->updateAudioRegions(song);
        REQUIRE(reference->getRegionStretchStatus("fitted") == StretchStatus::Pending);
        REQUIRE(reference->getMemoryCounters().decodedFiles == 1);
        letTheAudioThreadLetGo(*reference);
        previewExpected = playBlock(*reference, 9.0);
        previewLater = playBlock(*reference, 11.0);
        REQUIRE(stretchMadeWithin(*reference, "fitted", std::chrono::seconds(20)));
        reference->updateAudioRegions(song);
        letTheAudioThreadLetGo(*reference);
        REQUIRE(reference->getRegionPreparedBuffer("fitted") != nullptr);
        stretchExpected = playBlock(*reference, 9.0);
    }
    CHECK(peak(previewExpected) > 0.1f);
    CHECK(peak(stretchExpected) > 0.1f);
    CHECK(previewExpected != stretchExpected); // the preview and the stretch really differ

    {
        // Opened with the playhead already INSIDE the clip, the preview's window must
        // start filling where the preview will read -- which moves at the region's speed
        // (100/120 of the recording's), not at the recording's own. A wrong first guess
        // would make the first block a jump: silence where the song is playing. Beat 11 is
        // 1.8 s into the clip -- past the one-second cue kept from its start, which would
        // otherwise serve the block and hide a wrong guess (my first version, at beat 9).
        auto midSong = engineThatKeepsStretchesOnDisk();
        midSong->setPlayheadBeats(11.0);
        midSong->updateAudioRegions(song);
        REQUIRE(midSong->getRegionStretchStatus("fitted") == StretchStatus::Pending);
        letTheAudioThreadLetGo(*midSong);
        midSong->serviceMediaStreamsForTesting(); // the reader fills from its first guess
        CHECK(peak(previewLater) > 0.1f);
        CHECK(playBlock(*midSong, 11.0) == previewLater);
        CHECK(midSong->getMemoryCounters().streamJumpWaits == 0);
    }

    auto engine = engineThatKeepsStretchesOnDisk();
    engine->updateAudioRegions(song);
    CHECK(engine->getRegionStretchStatus("fitted") == StretchStatus::Pending);
    auto c = engine->getMemoryCounters();
    CHECK(c.decodedFiles == 0);
    CHECK(c.streamedFiles == 1);
    CHECK(c.streamingRegions == 1); // the preview's window onto the recording
    letTheAudioThreadLetGo(*engine);
    CHECK(playBlockAfterSeek(*engine, 9.0) == previewExpected);

    REQUIRE(stretchMadeWithin(*engine, "fitted", std::chrono::seconds(20)));
    engine->updateAudioRegions(song);
    letTheAudioThreadLetGo(*engine);
    c = engine->getMemoryCounters();
    CHECK(c.decodedFiles == 0);
    CHECK(c.diskStretchRegions == 1);
    CHECK(c.streamingRegions == 0);
    CHECK(playBlockAfterSeek(*engine, 9.0) == stretchExpected);

    // A tempo change: a new stretch, and still the file is never held whole.
    engine->setBpm(90.0);
    engine->updateAudioRegions(song);
    CHECK(engine->getRegionStretchStatus("fitted") == StretchStatus::Pending);
    CHECK(engine->getMemoryCounters().decodedFiles == 0);
    REQUIRE(stretchMadeWithin(*engine, "fitted", std::chrono::seconds(20)));
    engine->updateAudioRegions(song);
    CHECK(engine->getMemoryCounters().decodedFiles == 0);
    CHECK(engine->getMemoryCounters().diskStretchRegions == 1);
}
