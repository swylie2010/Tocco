/* ---------------------------------------------------------------------------
   F53 -- Room for the Song. Stage 1 (measure) and the byte-accounting half of
   stage 2 (bound the caches).

   WHAT THIS FILE PROVES.
   1. Buffer cost is worked out BEFORE allocation and a nonsense or overflowing
      shape is refused by arithmetic.
   2. The process-memory reading comes from Windows and moves when Tocco really
      allocates; an unavailable reading says "unknown", never 0.
   3. Ten files, then a hundred regions pointing at those same ten files: decoded
      memory does not multiply.
   4. A file changed on disk at the same path is decoded again -- the old engine
      kept playing the first version until the song was reopened. (Tocco's own
      writers use fresh names; this guards edits made outside Tocco.)
   5. The stretch cache is bounded by BYTES; an evicted render that a playing
      snapshot still holds is reported HELD, and it is released once the audio
      thread lets go.
   6. A file the machine cannot afford is refused with a named sentence, an
      UNKNOWN free-memory figure never refuses, and the file loads once there is room.

   Expected numbers come from the requirement (Rule 25): one second of 48 kHz
   stereo float is 48,000 x 2 x 4 = 384,000 bytes, whatever src/ computes.

   COST (Rule 28). One AudioEngine per case, no MainComponent. Writes at most ten
   one-second stereo WAVs (~190 KB each) to a private temp folder and deletes them.
   Six short tempo stretches. Measured addition to the suite: about 2 s.
   --------------------------------------------------------------------------- */

#include <catch2/catch_test_macros.hpp>
#include <engine/AudioEngine.h>
#include <engine/ResourceReport.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_core/juce_core.h>
#include <cmath>
#include <limits>
#include <memory>
#include <string>
#include <vector>

#include "TestFixtures.h"

using namespace MusiqueBox;

namespace {

constexpr double kSR = 48000.0;
constexpr uint64_t kOneSecondStereoFloat = 48000ull * 2ull * 4ull; // 384,000

struct TempFolder {
    juce::File dir;
    TempFolder() {
        dir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                  .getChildFile("tocco_f53_" + juce::Uuid().toString());
        dir.createDirectory();
    }
    ~TempFolder() { dir.deleteRecursively(); }
};

/** A stereo WAV of `seconds` at 48 kHz holding a sine at `hz`. */
juce::File writeTone(const juce::File& file, double hz, double seconds) {
    file.deleteFile();
    const int n = static_cast<int>(kSR * seconds);
    juce::AudioBuffer<float> buf(2, n);
    for (int c = 0; c < 2; ++c)
        for (int i = 0; i < n; ++i)
            buf.setSample(c, i, 0.5f * static_cast<float>(std::sin(2.0 * juce::MathConstants<double>::pi * hz * i / kSR)));
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::AudioFormatWriter> w(wav.createWriterFor(new juce::FileOutputStream(file), kSR, 2, 16, {}, 0));
    REQUIRE(w != nullptr);
    w->writeFromAudioSampleBuffer(buf, 0, n);
    return file;
}

AudioEngine::EngineAudioRegion regionFor(const juce::File& f, const std::string& id, double startBeat) {
    AudioEngine::EngineAudioRegion r;
    r.regionId = id;
    r.trackId = "trk_1";
    r.filePath = f.getFullPathName().toStdString();
    r.startBeat = startBeat;
    r.lengthBeats = 2.0; // one second at 120 BPM
    return r;
}

/** One audio block: the audio thread adopts the newest snapshot and retires the
    rest; then the message thread deletes the retired ones. */
void letTheAudioThreadLetGo(AudioEngine& engine) {
    juce::AudioBuffer<float> in(2, 512), out(2, 512);
    in.clear();
    juce::MidiBuffer midi;
    engine.processBlock(in, out, midi);
    engine.reclaimSnapshots();
}

} // namespace

TEST_CASE("F53 s1: buffer cost is known before allocating, and nonsense is refused", "[f53][resources]") {
    // Five minutes of 48 kHz stereo -- the spec's reference file.
    const auto fiveMinutes = estimateFloatBufferBytes(5 * 60 * 48000, 2);
    REQUIRE(fiveMinutes.has_value());
    CHECK(*fiveMinutes == 300ull * kOneSecondStereoFloat); // 115,200,000
    CHECK_FALSE(estimateFloatBufferBytes(-1, 2).has_value());
    CHECK_FALSE(estimateFloatBufferBytes(1000, 0).has_value());
    CHECK_FALSE(estimateFloatBufferBytes(std::numeric_limits<int64_t>::max(), 64).has_value());
    CHECK(estimateFloatBufferBytes(0, 2).value_or(1) == 0);
}

TEST_CASE("F53 s1: process memory comes from Windows and follows a real allocation", "[f53][resources]") {
    const auto before = measureProcessMemory();
#if JUCE_WINDOWS
    REQUIRE(before.privateBytes.has_value());
    REQUIRE(before.commitAvailable.has_value());
    CHECK(*before.privateBytes > kMiB);
    // Touch 64 MiB so it is committed, not just reserved.
    std::vector<char> block(64 * kMiB);
    for (size_t i = 0; i < block.size(); i += 4096) block[i] = static_cast<char>(i);
    const auto after = measureProcessMemory();
    REQUIRE(after.privateBytes.has_value());
    CHECK(*after.privateBytes >= *before.privateBytes + 48 * kMiB);
    CHECK(block[4096] == static_cast<char>(4096));
#endif
}

TEST_CASE("F53 s1: an unavailable reading is shown as unknown, never as zero", "[f53][resources]") {
    ResourceReport r; // nothing measured
    r.process.unavailableReason = "Windows did not report this process's memory (error 5).";
    const auto text = resourceReportForPerson(r);
    CHECK(text.find("using unknown") != std::string::npos);
    CHECK(text.find("Free on this computer: unknown") != std::string::npos);
    CHECK(text.find("error 5") != std::string::npos);
    const auto v = resourceReportToVar(r);
    CHECK(v["process"]["privateBytes"].isVoid());
    CHECK(v["process"]["commitAvailable"].isVoid());
    CHECK(v["underruns"].isVoid()); // -1 = the device did not say
}

TEST_CASE("F53 s2: a hundred regions over ten files decode ten files, not a hundred", "[f53][resources]") {
    TempFolder tmp;
    std::vector<juce::File> files;
    for (int i = 0; i < 10; ++i)
        files.push_back(writeTone(tmp.dir.getChildFile("take" + juce::String(i) + ".wav"), 220.0 + 55.0 * i, 1.0));

    auto owner = TestFixtures::makeEngine();
    AudioEngine& engine = *owner;
    engine.prepareToPlay(kSR, 512);
    engine.setBpm(120.0);

    std::vector<AudioEngine::EngineAudioRegion> regions;
    for (int i = 0; i < 10; ++i) regions.push_back(regionFor(files[i], "r" + std::to_string(i), 2.0 * i));
    engine.updateAudioRegions(regions);
    const auto ten = engine.getMemoryCounters();
    CHECK(ten.decodedFiles == 10);
    CHECK(ten.decodedMediaBytes == 10 * kOneSecondStereoFloat);
    CHECK(ten.regionsReferencingMedia == 10);

    for (int copy = 1; copy < 10; ++copy)
        for (int i = 0; i < 10; ++i)
            regions.push_back(regionFor(files[i], "r" + std::to_string(copy) + "_" + std::to_string(i), 20.0 * copy + 2.0 * i));
    REQUIRE(regions.size() == 100);
    engine.updateAudioRegions(regions);
    const auto hundred = engine.getMemoryCounters();
    CHECK(hundred.regionsReferencingMedia == 100);
    CHECK(hundred.decodedFiles == 10);
    CHECK(hundred.decodedMediaBytes == ten.decodedMediaBytes);
}

TEST_CASE("F53 s2: a file changed on disk at the same path plays its new audio", "[f53][resources]") {
    TempFolder tmp;
    auto file = writeTone(tmp.dir.getChildFile("edited.wav"), 440.0, 1.0);
    auto owner = TestFixtures::makeEngine();
    AudioEngine& engine = *owner;
    engine.prepareToPlay(kSR, 512);
    const auto region = regionFor(file, "edited", 0.0);
    engine.updateAudioRegions({region});
    REQUIRE(engine.getMemoryCounters().decodedMediaBytes == kOneSecondStereoFloat);

    // Edited outside Tocco: same path, two seconds now. Nudge the timestamp so the change is
    // visible even on a filesystem with coarse modification times.
    writeTone(file, 440.0, 2.0);
    file.setLastModificationTime(juce::Time::getCurrentTime() + juce::RelativeTime::seconds(5));
    engine.updateAudioRegions({region});
    CHECK(engine.getMemoryCounters().decodedMediaBytes == 2 * kOneSecondStereoFloat);
    auto buf = engine.getAudioBuffer(region.filePath);
    REQUIRE(buf != nullptr);
    CHECK(buf->getNumSamples() == 96000);
}

TEST_CASE("F53 s2: the stretch cache is bounded by bytes, and evicted audio is freed only after playback lets go",
          "[f53][resources][stretch]") {
    TempFolder tmp;
    auto file = writeTone(tmp.dir.getChildFile("loop.wav"), 330.0, 1.0);
    auto owner = TestFixtures::makeEngine();
    AudioEngine& engine = *owner;
    engine.prepareToPlay(kSR, 512);

    auto region = regionFor(file, "loop", 0.0);
    region.loopOriginalBpm = 120.0; // one second = two beats at 120
    engine.setBpm(100.0);
    engine.updateAudioRegions({region});
    auto first = engine.getRegionPreparedBuffer("loop");
    REQUIRE(first != nullptr);
    const uint64_t firstBytes = static_cast<uint64_t>(first->getNumChannels()) * first->getNumSamples() * sizeof(float);
    REQUIRE(engine.getMemoryCounters().derivedCacheBytes == firstBytes);

    // Room for about two renders of this size.
    const uint64_t budget = firstBytes * 5 / 2;
    engine.setDerivedCacheBudgetBytes(budget);
    for (double bpm : {104.0, 108.0, 112.0, 116.0, 124.0}) {
        engine.setBpm(bpm);
        engine.updateAudioRegions({region});
        const auto c = engine.getMemoryCounters();
        CHECK(c.derivedCacheBytes <= budget);
        CHECK(c.derivedCacheBudget == budget);
    }
    const auto evicted = engine.getMemoryCounters();
    CHECK(evicted.derivedCacheEntries <= 2);
    // `first` left the cache long ago, but this test (standing in for a playing
    // snapshot) still holds it -- so it is held, not reclaimed.
    CHECK(evicted.heldAfterEvictionBytes >= firstBytes);

    first.reset();
    letTheAudioThreadLetGo(engine);
    engine.updateAudioRegions({region}); // publish prunes the expired
    letTheAudioThreadLetGo(engine);
    CHECK(engine.getMemoryCounters().heldAfterEvictionBytes == 0);
}

TEST_CASE("F53 s2: a file the machine cannot afford is refused by name; unknown never refuses",
          "[f53][resources]") {
    TempFolder tmp;
    auto file = writeTone(tmp.dir.getChildFile("big take.wav"), 220.0, 1.0);
    auto owner = TestFixtures::makeEngine();
    AudioEngine& engine = *owner;
    engine.prepareToPlay(kSR, 512);
    const auto region = regionFor(file, "big", 0.0);

    // 100 KB above the 1 GiB reserve: 384 KB of audio does not fit.
    engine.setCommitAvailableProbeForTesting([] { return std::optional<uint64_t>(kGiB + 100 * 1024); });
    engine.updateAudioRegions({region});
    CHECK(engine.getAudioBuffer(region.filePath) == nullptr);
    const auto why = engine.getMediaRefusal(region.filePath);
    CHECK(why.find("big take.wav") != std::string::npos);
    CHECK(why.find("free") != std::string::npos);
    const auto refused = engine.getMemoryCounters();
    CHECK(refused.mediaRefusals == 1);
    CHECK(refused.decodedMediaBytes == 0);
    CHECK(resourceReportForPerson(engine.buildResourceReport()).find("big take.wav") != std::string::npos);

    // The OS would not say: that is not "0 free", so the file loads.
    engine.setCommitAvailableProbeForTesting([] { return std::optional<uint64_t>(); });
    engine.updateAudioRegions({region});
    REQUIRE(engine.getAudioBuffer(region.filePath) != nullptr);
    CHECK(engine.getMediaRefusal(region.filePath).empty());
    CHECK(engine.getMemoryCounters().mediaRefusals == 0);
}

TEST_CASE("F53 s2: clearing the stretch cache reports playing audio as held, not freed", "[f53][resources][stretch]") {
    TempFolder tmp;
    auto file = writeTone(tmp.dir.getChildFile("clear.wav"), 550.0, 1.0);
    auto owner = TestFixtures::makeEngine();
    AudioEngine& engine = *owner;
    engine.prepareToPlay(kSR, 512);
    auto region = regionFor(file, "clr", 0.0);
    region.loopOriginalBpm = 120.0;
    engine.setBpm(100.0);
    engine.updateAudioRegions({region});
    auto playing = engine.getRegionPreparedBuffer("clr");
    REQUIRE(playing != nullptr);
    const uint64_t bytes = static_cast<uint64_t>(playing->getNumChannels()) * playing->getNumSamples() * sizeof(float);

    engine.clearStretchCache();
    const auto c = engine.getMemoryCounters();
    CHECK(c.derivedCacheBytes == 0);
    CHECK(c.heldAfterEvictionBytes >= bytes);
}

TEST_CASE("F53 s4 (Q9): a stretch is kept while its file is in the song, and a closed song leaves none",
          "[f53][resources][stretch]") {
    TempFolder tmp;
    auto fileA = writeTone(tmp.dir.getChildFile("a.wav"), 330.0, 1.0);
    auto fileB = writeTone(tmp.dir.getChildFile("b.wav"), 440.0, 1.0);
    auto owner = TestFixtures::makeEngine();
    AudioEngine& engine = *owner;
    engine.prepareToPlay(kSR, 512);
    auto a = regionFor(fileA, "a", 0.0);
    auto b = regionFor(fileB, "b", 4.0);
    a.loopOriginalBpm = b.loopOriginalBpm = 120.0;

    // A tempo nudge leaves the old stretch as a spare: Undo gets it back without re-stretching.
    engine.setBpm(100.0);
    engine.updateAudioRegions({a});
    engine.setBpm(104.0);
    engine.updateAudioRegions({a});
    REQUIRE(engine.getMemoryCounters().derivedCacheEntries == 2);

    engine.updateAudioRegions({a, b});
    REQUIRE(engine.getMemoryCounters().derivedCacheEntries == 3);

    // No clip uses a.wav any more: both of its stretches go; b's stays.
    engine.updateAudioRegions({b});
    CHECK(engine.getMemoryCounters().derivedCacheEntries == 1);
    CHECK(engine.getRegionPreparedBuffer("b") != nullptr);

    // The song is closed: nothing of it stays cached.
    engine.updateAudioRegions({});
    const auto closed = engine.getMemoryCounters();
    CHECK(closed.derivedCacheEntries == 0);
    CHECK(closed.derivedCacheBytes == 0);
}
