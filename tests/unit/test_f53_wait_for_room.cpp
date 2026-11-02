/* ---------------------------------------------------------------------------
   F53 s3, sitting 2 -- Room for the Song: a job WAITS for memory instead of
   failing, and the engine no longer skips a song file without saying why.

   WHAT THIS FILE PROVES (spec §Stage 3: "The UI must remain interactive while a
   queued job waits for memory, and the agent must see the same reason").
   1. A job short of memory waits on its own worker, writes what it is waiting for
      into the job (the field the Jobs drawer and the agent's list_jobs both read),
      and carries on by itself once there is room. While it waits, the other lane
      still runs work -- nothing else is held up.
   2. Cancel while waiting ends the job promptly, with nothing written.
   3. A job that never gets room stops after its time limit and says it waited.
   4. Only memory waits. A cut-short file is refused at once (waiting cannot mend
      it), and outside a job the door refuses at once as it always did.
   5. A real whole-file job (song analysis), run as a job, waits and then finishes.
      (Until F53 s4 Q10 this was the frequency split; the split now streams --
      the Q10 cases at the end prove it needs no room and sounds the same.)
   6. The engine names a song file it will not play: a network path, and a file
      that is there but is not audio. Before, each was a bare `continue`.

   The "free memory" figure is faked through setCommitProbeForTests; nothing here
   allocates to make the machine short.

   COST (Rule 28). One 1 s WAV (~190 KB) and one 4-band split of it in a private
   temp folder deleted per case. Waits are 10-20 ms polls with clock deadlines.
   Measured addition: about 1 s.
   --------------------------------------------------------------------------- */

#include <catch2/catch_test_macros.hpp>
#include <agent/ServiceRegistry.h>
#include <engine/AudioEngine.h>
#include <engine/JobQueue.h>
#include <engine/MediaAdmission.h>
#include <engine/ResourceReport.h>
#include <engine/OfflineRenderService.h>
#include <engine/SharedMediaShelf.h>
#include <engine/AllocationFaults.h>
#include <engine/SongAnalyzer.h>
#include <state/CommandVocabulary.h>
#include <state/StateModels.h>
#include <engine/StemSeparator.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <map>
#include <iterator>
#include <memory>
#include <new>
#include <set>
#include <string>
#include <thread>
#include <engine/DiskRender.h>

#include "TestFixtures.h"

using namespace MusiqueBox;

namespace {

constexpr double kSR = 48000.0;
constexpr uint64_t kPlenty = 64ull * 1024ull * 1024ull * 1024ull; // 64 GiB: room for anything
constexpr uint64_t kShort = 1024ull;                               // 1 KiB: room for nothing

struct TempFolder {
    juce::File dir;
    TempFolder() {
        dir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                  .getChildFile("tocco_f53_wait_" + juce::Uuid().toString());
        dir.createDirectory();
    }
    ~TempFolder() { dir.deleteRecursively(); }
};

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

juce::File cutInHalf(const juce::File& from, const juce::File& to) {
    juce::MemoryBlock all;
    REQUIRE(from.loadFileAsData(all));
    REQUIRE(to.replaceWithData(all.getData(), all.getSize() / 2));
    return to;
}

/** A controllable "free memory" figure, and short waits; both restored at scope end. */
struct FakeMachine {
    std::shared_ptr<std::atomic<uint64_t>> free = std::make_shared<std::atomic<uint64_t>>(kShort);
    explicit FakeMachine(std::chrono::milliseconds giveUpAfter = std::chrono::seconds(10)) {
        auto f = free;
        setCommitProbeForTests([f]() -> std::optional<uint64_t> { return f->load(); });
        setMemoryWaitTimesForTests({std::chrono::milliseconds(10), giveUpAfter});
    }
    ~FakeMachine() {
        setCommitProbeForTests({});
        setMemoryWaitTimesForTests({});
    }
};

using WorkFn = std::function<bool(std::function<bool()>, std::function<void(float)>, std::string&, std::string&)>;

/** A job that asks the waiting door about `file` and records the door's answer. */
WorkFn askTheDoor(juce::File file, std::shared_ptr<MediaAdmission> answer) {
    return [file, answer](std::function<bool()>, std::function<void(float)>, std::string& error, std::string&) {
        juce::AudioFormatManager formats;
        formats.registerBasicFormats();
        std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(file));
        *answer = admitWholeDecodeOrWait(reader.get(), file, "analyse it");
        error = answer->sentence;
        return answer->admitted();
    };
}

Job snapshot(const JobQueue& q, const std::string& id) {
    Job j;
    REQUIRE(q.getJob(id, j));
    return j;
}

/** Poll until `pred` holds or `limit` passes (a clock deadline, Rule 23). */
template <typename Pred>
bool within(std::chrono::milliseconds limit, Pred pred) {
    const auto until = std::chrono::steady_clock::now() + limit;
    for (; std::chrono::steady_clock::now() < until; std::this_thread::sleep_for(std::chrono::milliseconds(5)))
        if (pred()) return true;
    return pred();
}

bool finished(const Job& j) {
    return j.status != JobStatus::Queued && j.status != JobStatus::Running;
}

} // namespace

TEST_CASE("F53 s3: a job short of memory waits, says why, and goes on by itself once there is room",
          "[f53][admission][wait]") {
    TempFolder tmp;
    const auto file = writeTone(tmp.dir.getChildFile("song.wav"), 1.0);
    FakeMachine machine;
    JobQueue q;
    auto answer = std::make_shared<MediaAdmission>();
    const auto id = q.enqueue("song_analysis", "Analyze", 1, askTheDoor(file, answer));

    REQUIRE(within(std::chrono::seconds(3), [&] { return !snapshot(q, id).waitingFor.empty(); }));
    const auto waiting = snapshot(q, id);
    CHECK(waiting.status == JobStatus::Running);
    CHECK(waiting.waitingFor.find("Waiting for memory") != std::string::npos);
    CHECK(waiting.waitingFor.find("Cancel") != std::string::npos);
    // The same words through listJobs -- what the agent's list_jobs and the drawer read.
    bool listed = false;
    for (const auto& j : q.listJobs()) listed |= (j.jobId == id && j.waitingFor == waiting.waitingFor);
    CHECK(listed);

    // Nothing else is held up: the other lane runs work while this one waits.
    const auto other = q.enqueue("loop_verify", "Other work", 1,
        [](std::function<bool()>, std::function<void(float)>, std::string&, std::string&) { return true; },
        nullptr, "", nullptr, {}, JobLane::Background);
    CHECK(within(std::chrono::seconds(3), [&] { return snapshot(q, other).status == JobStatus::Done; }));
    CHECK(snapshot(q, id).status == JobStatus::Running); // still waiting, not failed

    machine.free->store(kPlenty); // room frees up
    REQUIRE(within(std::chrono::seconds(3), [&] { return finished(snapshot(q, id)); }));
    const auto done = snapshot(q, id);
    CHECK(done.status == JobStatus::Done);
    CHECK(done.waitingFor.empty());
    CHECK(answer->admitted());
}

TEST_CASE("F53 s3: Cancel while waiting for memory ends the job promptly", "[f53][admission][wait]") {
    TempFolder tmp;
    const auto file = writeTone(tmp.dir.getChildFile("song.wav"), 1.0);
    FakeMachine machine;
    JobQueue q;
    auto answer = std::make_shared<MediaAdmission>();
    const auto id = q.enqueue("song_analysis", "Analyze", 1, askTheDoor(file, answer));
    REQUIRE(within(std::chrono::seconds(3), [&] { return !snapshot(q, id).waitingFor.empty(); }));

    const auto cancelledAt = std::chrono::steady_clock::now();
    REQUIRE(q.cancelJob(id));
    // The door must notice and return; the worker is then free for the next job.
    const auto next = q.enqueue("after", "After", 1,
        [](std::function<bool()>, std::function<void(float)>, std::string&, std::string&) { return true; });
    REQUIRE(within(std::chrono::seconds(3), [&] { return snapshot(q, next).status == JobStatus::Done; }));
    CHECK(std::chrono::steady_clock::now() - cancelledAt < std::chrono::milliseconds(1500));
    CHECK(snapshot(q, id).status == JobStatus::Cancelled);
    CHECK(answer->code == "media_cancelled");
}

TEST_CASE("F53 s3: a job that never gets room stops at its limit and says it waited", "[f53][admission][wait]") {
    TempFolder tmp;
    const auto file = writeTone(tmp.dir.getChildFile("song.wav"), 1.0);
    FakeMachine machine(std::chrono::milliseconds(150));
    JobQueue q;
    auto answer = std::make_shared<MediaAdmission>();
    const auto id = q.enqueue("song_analysis", "Analyze", 1, askTheDoor(file, answer));
    REQUIRE(within(std::chrono::seconds(3), [&] { return finished(snapshot(q, id)); }));
    const auto j = snapshot(q, id);
    CHECK(j.status == JobStatus::Failed);
    CHECK(j.waitingFor.empty());
    CHECK(answer->code == "media_low_memory");
    CHECK(j.error.find("waited") != std::string::npos);
    CHECK(j.error.find("'song.wav'") != std::string::npos);
    CHECK(j.error.find("Close other programs") != std::string::npos);
}

TEST_CASE("F53 s3: only memory waits -- a broken file, or a caller outside a job, is refused at once",
          "[f53][admission][wait]") {
    TempFolder tmp;
    const auto whole = writeTone(tmp.dir.getChildFile("whole.wav"), 1.0);
    const auto cut = cutInHalf(whole, tmp.dir.getChildFile("cut.wav"));
    FakeMachine machine; // short of memory the whole time

    SECTION("a cut-short file inside a job is refused without waiting") {
        JobQueue q;
        auto answer = std::make_shared<MediaAdmission>();
        const auto id = q.enqueue("song_analysis", "Analyze", 1, askTheDoor(cut, answer));
        REQUIRE(within(std::chrono::seconds(3), [&] { return finished(snapshot(q, id)); }));
        CHECK(snapshot(q, id).status == JobStatus::Failed);
        CHECK(answer->code == "media_truncated");
    }
    SECTION("outside a job, short of memory is refused at once, as before") {
        juce::AudioFormatManager formats;
        formats.registerBasicFormats();
        std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(whole));
        const auto started = std::chrono::steady_clock::now();
        const auto door = admitWholeDecodeOrWait(reader.get(), whole, "analyse it");
        CHECK(door.code == "media_low_memory");
        CHECK(std::chrono::steady_clock::now() - started < std::chrono::milliseconds(500));
        CHECK_FALSE(JobQueue::noteCurrentJobWaiting("nobody to tell")); // off a worker: no job
    }
}

TEST_CASE("F53 s3: the real song analysis, run as a job, waits for room and then finishes",
          "[f53][admission][wait]") {
    // Until F53 s4 (Q10) this case used the frequency split. The split now streams and
    // never needs the song in memory (see the Q10 cases below), so the proof that a REAL
    // whole-file job is wired to the waiting door moved to song analysis.
    TempFolder tmp;
    const auto file = writeTone(tmp.dir.getChildFile("song.wav"), 1.0);
    FakeMachine machine;
    JobQueue q;
    const auto id = q.enqueue("song_analysis", "Analyze", 5,
        [file](std::function<bool()> cancelled, std::function<void(float)>, std::string& error, std::string&) {
            std::string whyNot;
            const auto data = SongAnalyzer::analyzeAudioFile(file.getFullPathName().toStdString(),
                                                             nullptr, nullptr, cancelled, &whyNot);
            error = whyNot;
            return data.hasAnalysis;
        });
    REQUIRE(within(std::chrono::seconds(3), [&] { return !snapshot(q, id).waitingFor.empty(); }));
    CHECK(snapshot(q, id).waitingFor.find("Waiting for memory") != std::string::npos);
    machine.free->store(kPlenty);
    REQUIRE(within(std::chrono::seconds(10), [&] { return finished(snapshot(q, id)); }));
    const auto j = snapshot(q, id);
    INFO(j.error);
    CHECK(j.status == JobStatus::Done);
}

namespace {

/** The split runs only as a registered service (R28); register it the way R28's own tests
    do, so a case does not depend on which case ran before it. */
void registerSplitService() {
    auto& registry = ServiceRegistry::getInstance();
    registry.clearForTesting();
    const auto manifest = juce::File::getCurrentWorkingDirectory()
        .getChildFile("assets").getChildFile("services").getChildFile("stem_separator.json");
    REQUIRE(registry.registerServiceFromJson(juce::JSON::parse(manifest), manifest));
}

juce::AudioBuffer<float> decodeWhole(const juce::File& file) {
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(file));
    REQUIRE(reader != nullptr);
    juce::AudioBuffer<float> buf(static_cast<int>(reader->numChannels), static_cast<int>(reader->lengthInSamples));
    REQUIRE(reader->read(&buf, 0, buf.getNumSamples(), 0, true, true));
    return buf;
}

/** A tone with a beat in it, so every band (and the transient band) carries signal. */
juce::File writeBusyMix(const juce::File& file, double seconds) {
    const int n = static_cast<int>(kSR * seconds);
    juce::AudioBuffer<float> buf(2, n);
    for (int i = 0; i < n; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(kSR);
        const float kick = (i % 12000) < 400 ? 0.4f : 0.0f;
        const float v = 0.2f * std::sin(2.0f * 3.14159265f * 80.0f * t)
                      + 0.2f * std::sin(2.0f * 3.14159265f * 1000.0f * t) + kick;
        buf.setSample(0, i, v);
        buf.setSample(1, i, 0.8f * v);
    }
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::AudioFormatWriter> w(wav.createWriterFor(new juce::FileOutputStream(file), kSR, 2, 16, {}, 0));
    REQUIRE(w != nullptr);
    REQUIRE(w->writeFromAudioSampleBuffer(buf, 0, n));
    return file;
}

/** The split as it was before F53 s4, one whole channel at a time, kept here as an
    INDEPENDENT reference: Tocco's buffer and file splits now share one chunked kernel,
    so comparing them to each other could not see a fault at a chunk edge. */
std::map<std::string, juce::AudioBuffer<float>> referenceSplit(const juce::AudioBuffer<float>& mix, double rate) {
    const int chs = mix.getNumChannels(), n = mix.getNumSamples();
    std::map<std::string, juce::AudioBuffer<float>> out;
    for (const char* name : {"bass", "drums", "vocals", "other"}) out[name].setSize(chs, n);
    const float dt = 1.0f / static_cast<float>(rate);
    const float aBass = dt / ((1.0f / (2.0f * 3.14159265f * 250.0f)) + dt);
    const float aLow = dt / ((1.0f / (2.0f * 3.14159265f * 300.0f)) + dt);
    const float aHigh = dt / ((1.0f / (2.0f * 3.14159265f * 3400.0f)) + dt);
    for (int ch = 0; ch < chs; ++ch) {
        const float* in = mix.getReadPointer(ch);
        float* b = out["bass"].getWritePointer(ch);
        float* d = out["drums"].getWritePointer(ch);
        float* v = out["vocals"].getWritePointer(ch);
        float* o = out["other"].getWritePointer(ch);
        float lastBass = 0.0f, lastLow = 0.0f, lastHigh = 0.0f;
        for (int i = 0; i < n; ++i) {
            lastBass += aBass * (in[i] - lastBass);
            b[i] = lastBass;
            lastLow += aLow * (in[i] - lastLow);
            lastHigh += aHigh * ((in[i] - lastLow) - lastHigh);
            v[i] = lastHigh;
            const float hp = in[i] - lastBass;
            const float transient = i > 0 ? std::abs(hp - (in[i - 1] - b[i - 1])) : 0.0f;
            d[i] = hp * std::min(1.0f, transient * 4.0f);
            o[i] = in[i] - (b[i] + v[i] + d[i] * 0.5f);
        }
    }
    return out;
}

/** The old confidence: 1 - |correlation of the band with (mix - band)|, two-pass. */
float referenceConfidence(const juce::AudioBuffer<float>& band, const juce::AudioBuffer<float>& mix) {
    juce::AudioBuffer<float> rest(mix);
    for (int ch = 0; ch < rest.getNumChannels(); ++ch)
        rest.addFrom(ch, 0, band, ch, 0, band.getNumSamples(), -1.0f);
    return std::clamp(1.0f - std::abs(StemSeparator::calculateBufferCorrelation(band, rest)), 0.0f, 1.0f);
}

float worstDifference(const juce::AudioBuffer<float>& a, const juce::AudioBuffer<float>& b) {
    REQUIRE(a.getNumSamples() == b.getNumSamples());
    REQUIRE(a.getNumChannels() == b.getNumChannels());
    float worst = 0.0f;
    for (int ch = 0; ch < a.getNumChannels(); ++ch)
        for (int i = 0; i < a.getNumSamples(); ++i)
            worst = std::max(worst, std::abs(a.getSample(ch, i) - b.getSample(ch, i)));
    return worst;
}

} // namespace

TEST_CASE("F53 s4 (Q10): the frequency split streams -- it needs no room for the song and hands back no copies",
          "[f53][separation][q10]") {
    // Found by the stage-4 qualification run: separating one 5-minute take lifted Tocco by
    // ~880 MiB for a second or two -- the whole mix, four whole bands, four more copies of
    // them in the result, and a whole "remainder" per band -- and then the result carried
    // the four bands on to every caller, though they were already on disk.
    // Now: the split reads, splits and writes in chunks. On a machine with room for nothing
    // it must still finish WITHOUT waiting, and its result carries files, not audio.
    registerSplitService();
    TempFolder tmp;
    const auto file = writeTone(tmp.dir.getChildFile("song.wav"), 1.0);
    const auto stems = tmp.dir.getChildFile("stems");
    FakeMachine machine; // room for nothing, never raised in this case
    JobQueue q;
    auto result = std::make_shared<StemSeparationResult>();
    const auto id = q.enqueue("source_separation", "Separate Into Stems", 5,
        [file, stems, result](std::function<bool()> cancelled, std::function<void(float)>, std::string& error, std::string&) {
            *result = StemSeparator::separateAudioFile(file, stems, kSR, cancelled);
            error = result->refusalReason;
            return result->success;
        });
    REQUIRE(within(std::chrono::seconds(10), [&] { return finished(snapshot(q, id)); }));
    const auto j = snapshot(q, id);
    INFO(j.error);
    CHECK(j.status == JobStatus::Done);
    CHECK(j.waitingFor.empty());
    CHECK(result->stems.empty());
    REQUIRE(result->stemFiles.size() == 4);
    for (const auto& [name, stemFile] : result->stemFiles) {
        INFO(name);
        CHECK(decodeWhole(stemFile).getNumSamples() == static_cast<int>(kSR));
    }
}

TEST_CASE("F53 s4 (Q10): the chunked split sounds exactly like the old whole-song split",
          "[f53][separation][q10]") {
    // 3 s at 48 kHz spans several of the split's chunks, so a filter that forgot its
    // memory at a chunk edge, or a transient band that lost its previous sample there,
    // shows up as a difference from the whole-song reference.
    registerSplitService();
    TempFolder tmp;
    const auto file = writeBusyMix(tmp.dir.getChildFile("mix.wav"), 3.0);
    const auto mix = decodeWhole(file);
    const auto reference = referenceSplit(mix, kSR);
    const auto inMemory = StemSeparator::separateAudioBuffer(mix, kSR);
    REQUIRE(inMemory.success);
    const auto onDisk = StemSeparator::separateAudioFile(file, tmp.dir.getChildFile("stems"), kSR);
    INFO(onDisk.refusalReason);
    REQUIRE(onDisk.success);

    for (const char* name : {"vocals", "drums", "bass", "other"}) {
        INFO(name);
        const auto& expected = reference.at(name);
        CHECK(worstDifference(inMemory.stems.at(name), expected) == 0.0f); // same arithmetic, same order
        // The stem files are 16-bit: one step of rounding, no more.
        CHECK(worstDifference(decodeWhole(onDisk.stemFiles.at(name)), expected) <= 1.5f / 32768.0f);
        const float oldConfidence = referenceConfidence(expected, mix);
        CHECK(std::abs(inMemory.perStemConfidence.at(name) - oldConfidence) < 1.0e-4f);
        CHECK(std::abs(onDisk.perStemConfidence.at(name) - oldConfidence) < 1.0e-4f);
    }
}

TEST_CASE("F53 s4: a tempo stretch is prepared as a job, not on the caller's thread, and sounds the same",
          "[f53][stretch][background]") {
    // Found by the stage-4 qualification run: one tempo change on a 5-minute region
    // held the message thread past the agent's 5 s limit. Now the sync returns at
    // once, the region is Pending (the varispeed preview plays), and the job's result
    // is identical to what the old on-the-spot stretch made.
    TempFolder tmp;
    const auto file = writeTone(tmp.dir.getChildFile("loop.wav"), 4.0);
    AudioEngine::EngineAudioRegion region;
    region.regionId = "loop";
    region.trackId = "trk_1";
    region.filePath = file.getFullPathName().toStdString();
    region.startBeat = 0.0;           // the song's start (left out once: Debug read stack garbage here)
    region.lengthBeats = 8.0;         // four seconds at 120 BPM
    region.loopOriginalBpm = 120.0;   // recorded at 120 ...
    auto spot = TestFixtures::makeEngine();
    spot->prepareToPlay(kSR, 512);
    spot->setBpm(100.0);              // ... played at 100: a real stretch
    spot->updateAudioRegions({region});
    // If the on-the-spot stretch is missing, say which of its four reasons it was:
    // no stretch needed, the file never decoded, the stretcher gave nothing, or the
    // engine sent it to the background after all.
    const auto spotCounters = spot->getMemoryCounters();
    INFO("status=" << static_cast<int>(spot->getRegionStretchStatus("loop"))
         << " decodedFiles=" << spotCounters.decodedFiles
         << " streamedFiles=" << spotCounters.streamedFiles
         << " refusal='" << spotCounters.lastRefusal << "'"
         << " message='" << spot->getRegionStretchStatusMessage("loop", 100.0) << "'");
    REQUIRE(spot->getRegionPreparedBuffer("loop") != nullptr);
    // A COPY, and the first engine gone: while anything holds its stretch, the shared
    // shelf (Q4) would hand it to the engine below and there would be no job to prove.
    const auto onTheSpot = std::make_shared<juce::AudioBuffer<float>>(*spot->getRegionPreparedBuffer("loop"));
    spot.reset();

    auto owner = TestFixtures::makeEngine();
    AudioEngine& engine = *owner;
    engine.prepareToPlay(kSR, 512);
    engine.setBpm(100.0);
    engine.setPrepareStretchesInBackground(true);
    engine.updateAudioRegions({region});
    CHECK(engine.getRegionStretchStatus("loop") == StretchStatus::Pending); // nothing stretched on this thread
    CHECK(engine.getRegionPreparedBuffer("loop") == nullptr);                 // the varispeed preview plays

    // Headless tests have no message loop to wake the engine: install as the app would.
    REQUIRE(within(std::chrono::seconds(20), [&] {
        engine.installPreparedTimingRenders();
        return engine.getRegionStretchStatus("loop") == StretchStatus::Ready;
    }));
    const auto prepared = engine.getRegionPreparedBuffer("loop");
    REQUIRE(prepared != nullptr);
    REQUIRE(prepared->getNumSamples() == onTheSpot->getNumSamples());
    REQUIRE(prepared->getNumChannels() == onTheSpot->getNumChannels());
    bool same = true;
    for (int c = 0; c < prepared->getNumChannels() && same; ++c)
        for (int i = 0; i < prepared->getNumSamples() && same; ++i)
            same = prepared->getSample(c, i) == onTheSpot->getSample(c, i);
    CHECK(same);

    // Save carries every job's resultRef into the song folder as MEDIA. The first version put
    // the cache key there -- it begins with the audio file's path -- and every save after a
    // stretch failed: "Failed to copy 'loop.wav:0.9231:...'" (caught by the MCP E2E).
    bool sawStretchJob = false;
    for (const auto& job : JobQueue::getSharedJobQueue().listJobs()) {
        if (job.kind != "tempo_stretch") continue;
        sawStretchJob = true;
        INFO(job.jobId << " resultRef=" << job.resultRef);
        CHECK(job.resultRef.empty());
    }
    CHECK(sawStretchJob);
}

TEST_CASE("F53 s4: stretches a song is playing stay put when they outgrow the cache budget",
          "[f53][stretch][pins]") {
    // Found by the qualification run: eight in-use 5-minute stretches (~880 MB) in a
    // 256 MiB cache evicted each other, and every sync made the evicted ones again --
    // a 34 s make/evict cycle for 30 minutes. In use = pinned; the budget governs spares.
    TempFolder tmp;
    struct RendersHere {   // F73: the fourth's copy is written to disk -- into this test's own folder
        explicit RendersHere(const juce::File& d) { DiskRender::setRootForTesting(d); }
        ~RendersHere() { DiskRender::setRootForTesting({}); }
    } renders(tmp.dir.getChildFile("renders"));
    auto owner = TestFixtures::makeEngine();
    AudioEngine& engine = *owner;
    engine.prepareToPlay(kSR, 512);
    engine.setBpm(100.0);
    std::vector<AudioEngine::EngineAudioRegion> regions;
    for (int i = 0; i < 4; ++i) {
        AudioEngine::EngineAudioRegion r;
        r.regionId = "loop" + std::to_string(i);
        r.trackId = "trk_" + std::to_string(i);
        r.filePath = writeTone(tmp.dir.getChildFile("loop" + juce::String(i) + ".wav"), 1.0)
                         .getFullPathName().toStdString();
        r.startBeat = 2.0 * i;
        r.lengthBeats = 2.0;
        r.loopOriginalBpm = 120.0;
        regions.push_back(r);
    }
    const auto fourth = regions.back();
    regions.pop_back();
    engine.updateAudioRegions(regions); // three stretches made under the default budget
    const auto one = engine.getRegionPreparedBuffer("loop0");
    REQUIRE(one != nullptr);
    const uint64_t each = static_cast<uint64_t>(one->getNumChannels()) * one->getNumSamples() * sizeof(float);
    // Room for one and a half. The budget is enforced when a render is STORED, so a
    // fourth region's new stretch is what pushes the first three out of the cache --
    // while the song is still playing all of them.
    engine.setDerivedCacheBudgetBytes(each * 3 / 2);
    regions.push_back(fourth);
    engine.updateAudioRegions(regions);
    std::vector<std::shared_ptr<juce::AudioBuffer<float>>> before;
    for (const auto& r : regions) before.push_back(engine.getRegionPreparedBuffer(r.regionId));
    engine.updateAudioRegions(regions); // an ordinary re-sync (any edit does one)
    // The three playing copies stay put: the same audio, never evicted and made again.
    for (size_t i = 0; i + 1 < regions.size(); ++i) {
        INFO(regions[i].regionId);
        REQUIRE(before[i] != nullptr);
        CHECK(engine.getRegionPreparedBuffer(regions[i].regionId) == before[i]); // the same audio, not made again
        CHECK(engine.getRegionStretchStatus(regions[i].regionId) == StretchStatus::Ready);
    }
    // F73 changed what happens to the FOURTH: three copies already playing from memory are
    // past this budget, so its copy waits on disk and plays through a window, instead of being
    // added to memory (the 64-track qualification run held 1.1 GB of playing copies this way).
    CHECK(before.back() == nullptr);   // not a buffer in memory...
    CHECK(engine.getRegionStretchStatus(fourth.regionId) == StretchStatus::Ready);   // ...but made
    const auto c = engine.getMemoryCounters();
    CHECK(c.diskStretchRegions == 1);
    CHECK(c.derivedCacheBytes + c.heldAfterEvictionBytes <= 3 * each);   // the fourth added nothing to memory
}

TEST_CASE("F53 s3: the engine says why it is not playing a song file it used to skip in silence",
          "[f53][admission][engine]") {
    TempFolder tmp;
    const auto good = writeTone(tmp.dir.getChildFile("good.wav"), 1.0);
    const auto notAudio = tmp.dir.getChildFile("notes.wav");
    REQUIRE(notAudio.replaceWithText("this is a text file with a .wav name"));
    const std::string network = "\\\\some-server\\share\\song.wav";

    auto owner = TestFixtures::makeEngine();
    AudioEngine& engine = *owner;
    engine.prepareToPlay(kSR, 512);
    std::vector<AudioEngine::EngineAudioRegion> regions;
    for (const auto& path : {good.getFullPathName().toStdString(), notAudio.getFullPathName().toStdString(), network}) {
        AudioEngine::EngineAudioRegion r;
        r.regionId = "r" + std::to_string(regions.size());
        r.trackId = "trk_1";
        r.filePath = path;
        r.startBeat = 2.0 * static_cast<double>(regions.size());
        r.lengthBeats = 2.0;
        regions.push_back(r);
    }
    engine.updateAudioRegions(regions);

    CHECK(engine.getMediaRefusal(good.getFullPathName().toStdString()).empty());
    const auto damaged = engine.getMediaRefusal(notAudio.getFullPathName().toStdString());
    CHECK(damaged.find("'notes.wav' could not be read as audio") != std::string::npos);
    const auto remote = engine.getMediaRefusal(network);
    CHECK(remote.find("network path") != std::string::npos);
    CHECK(engine.getMemoryCounters().mediaRefusals == 2);
}

namespace {
/** A one-track song whose only region is `file`, recorded at 120 BPM and played at
    100 -- so it plays through a tempo stretch, the expensive thing to make twice. */
ProjectState stretchedSong(const juce::File& file) {
    ProjectState song;
    song.bpm = 100.0;
    Track track;
    track.id = "trk_q4";
    track.name = "Q4";
    track.type = TrackType::Audio;
    Region region;
    region.id = "rgn_q4";
    region.type = RegionType::Audio;
    region.startBeat = 0.0;
    region.lengthBeats = 8.0;
    region.loopOriginalBpm = 120.0;
    region.fileReference = file.getFullPathName().toStdString();
    Take take;
    take.takeId = "take_q4";
    take.fileReference = region.fileReference;
    region.takes.push_back(take);
    region.activeTakeId = take.takeId;
    track.regions.push_back(region);
    song.tracks.push_back(track);
    return song;
}

OfflineRenderResult exportOf(const ProjectState& song) {
    OfflineRenderParams params;
    params.startBeat = 0.0;
    params.endBeat = 8.0;
    params.sampleRate = static_cast<int>(kSR);
    return OfflineRenderService::renderToBuffer(song, params);
}
} // namespace

TEST_CASE("F53 s4 (Q4): an export borrows the audio the song already holds and sounds the same",
          "[f53][export][shared]") {
    // Found by the stage-4 qualification run: an export built its own engine, which
    // decoded every file and made every tempo stretch again -- +1.15 GB in 9 s on the
    // ten-file workload, and the run had to stop itself. Spec s3: share immutable input.
    TempFolder tmp;
    const auto file = writeTone(tmp.dir.getChildFile("song.wav"), 4.0);
    auto song = stretchedSong(file);
    song.projectFilePath = tmp.dir.getChildFile("q4.tocco").getFullPathName().toStdString();
    auto& shelf = SharedMediaShelf::instance();

    shelf.resetHitsForTesting();
    const auto alone = exportOf(song); // nothing playing: the export makes its own
    REQUIRE(alone.success);
    REQUIRE(alone.peakMagnitude > 0.1f); // a silent export would make "sounds the same" pass vacuously
    CHECK(shelf.hitsForTesting() == 0);

    auto live = TestFixtures::makeEngine();
    live->prepareToPlay(kSR, 512);
    live->syncProjectGlobalState(song);
    std::string why;
    REQUIRE(syncEngineTracks(song, *live, &why));
    REQUIRE(live->getAudioBuffer(song.tracks[0].regions[0].fileReference) != nullptr);

    shelf.resetHitsForTesting();
    const auto shared = exportOf(song);
    REQUIRE(shared.success);
    CHECK(shelf.hitsForTesting() >= 2); // the decoded file AND its stretch were borrowed

    REQUIRE(shared.buffer.getNumSamples() == alone.buffer.getNumSamples());
    bool same = true;
    for (int c = 0; c < shared.buffer.getNumChannels() && same; ++c)
        for (int i = 0; i < shared.buffer.getNumSamples() && same; ++i)
            same = shared.buffer.getSample(c, i) == alone.buffer.getSample(c, i);
    CHECK(same); // borrowing changes the memory, never the sound
}

TEST_CASE("F53 s4 (Q4): the shared shelf keeps nothing alive and never mixes up versions",
          "[f53][export][shared]") {
    auto& shelf = SharedMediaShelf::instance();
    auto held = std::make_shared<juce::AudioBuffer<float>>(2, 64);
    auto stretch = std::make_shared<juce::AudioBuffer<float>>(2, 80);
    shelf.offerDecoded("q4-shelf-a.wav", "100@1", held, kSR);
    shelf.offerDerived("q4-shelf-a.wav:0.8333", held, stretch);

    CHECK(shelf.findDecoded("q4-shelf-a.wav", "100@1").buffer == held);
    CHECK(shelf.findDecoded("q4-shelf-a.wav", "200@2").buffer == nullptr);   // the file changed on disk
    CHECK(shelf.findDerived("q4-shelf-a.wav:0.8333", held) == stretch);
    auto otherRecording = std::make_shared<juce::AudioBuffer<float>>(2, 64);
    CHECK(shelf.findDerived("q4-shelf-a.wav:0.8333", otherRecording) == nullptr); // same key, other source

    std::weak_ptr<juce::AudioBuffer<float>> watch = stretch;
    stretch.reset();
    CHECK(watch.expired());                                               // the shelf held no reference
    CHECK(shelf.findDerived("q4-shelf-a.wav:0.8333", held) == nullptr);
    held.reset();
    CHECK(shelf.findDecoded("q4-shelf-a.wav", "100@1").buffer == nullptr);
}

// ---------------------------------------------------------------------------
// F53 s4 fault injection: Windows refuses memory AFTER the admission door said yes.
// The door cannot see another program take the memory in between, so the two
// allocations that catch std::bad_alloc must turn it into a sentence, keep the
// rest of the song playing, and recover at the next edit once memory is back.
// ---------------------------------------------------------------------------
namespace {
std::vector<AudioEngine::EngineAudioRegion> regionsOver(const std::vector<juce::File>& files) {
    std::vector<AudioEngine::EngineAudioRegion> regions;
    for (const auto& f : files) {
        AudioEngine::EngineAudioRegion r;
        r.regionId = "r" + std::to_string(regions.size());
        r.trackId = "trk_1";
        r.filePath = f.getFullPathName().toStdString();
        r.startBeat = 2.0 * static_cast<double>(regions.size());
        r.lengthBeats = 2.0;
        regions.push_back(r);
    }
    return regions;
}
} // namespace

TEST_CASE("F53 s4: a file Windows will not give memory for is named, the rest still plays, and it comes back",
          "[f53][admission][engine][faults]") {
    TempFolder tmp;
    // Fresh names: no other engine can have them on the shared shelf.
    const auto first = writeTone(tmp.dir.getChildFile("fault_first_" + juce::Uuid().toString() + ".wav"), 1.0);
    const auto second = writeTone(tmp.dir.getChildFile("fault_second_" + juce::Uuid().toString() + ".wav"), 1.0);
    auto owner = TestFixtures::makeEngine();
    AudioEngine& engine = *owner;
    engine.prepareToPlay(kSR, 512);
    const auto firstPath = first.getFullPathName().toStdString();
    const auto secondPath = second.getFullPathName().toStdString();

    {
        ScopedAllocationFaults refuse(1); // the first whole-file load fails
        engine.updateAudioRegions(regionsOver({first, second}));
    }
    const auto said = engine.getMediaRefusal(firstPath);
    CHECK(said.find("ran out of memory loading " + first.getFileName().toStdString()) != std::string::npos);
    CHECK(said.find("not playing") != std::string::npos);
    CHECK(engine.getMediaRefusal(secondPath).empty()); // one refusal does not take the song with it
    auto c = engine.getMemoryCounters();
    CHECK(c.mediaRefusals == 1);
    CHECK(c.decodedFiles == 1);

    engine.updateAudioRegions(regionsOver({first, second})); // the next edit, memory back
    CHECK(engine.getMediaRefusal(firstPath).empty());
    c = engine.getMemoryCounters();
    CHECK(c.mediaRefusals == 0);
    CHECK(c.decodedFiles == 2);
}

TEST_CASE("F53 s4: a streamed file whose read-ahead window cannot get memory is named, then streams later",
          "[f53][streaming][engine][faults]") {
    TempFolder tmp;
    const auto file = writeTone(tmp.dir.getChildFile("fault_stream_" + juce::Uuid().toString() + ".wav"), 1.0);
    auto owner = TestFixtures::makeEngine();
    AudioEngine& engine = *owner;
    engine.prepareToPlay(kSR, 512);
    engine.setStreamingThresholdBytes(0); // stream even this short file
    const auto path = file.getFullPathName().toStdString();

    {
        ScopedAllocationFaults refuse(1); // the window's memory is refused
        engine.updateAudioRegions(regionsOver({file}));
    }
    const auto said = engine.getMediaRefusal(path);
    CHECK(said.find("ran out of memory setting up playback of " + file.getFileName().toStdString()) != std::string::npos);
    CHECK(engine.getMemoryCounters().mediaRefusals == 1);

    engine.updateAudioRegions(regionsOver({file}));
    CHECK(engine.getMediaRefusal(path).empty());
    const auto c = engine.getMemoryCounters();
    CHECK(c.mediaRefusals == 0);
    CHECK(c.streamedFiles == 1);
}

TEST_CASE("F53 s4: a tempo stretch job Windows will not give memory for says so, and the region keeps its preview",
          "[f53][stretch][background][faults]") {
    TempFolder tmp;
    // A fresh name: no other engine can hand this stretch over from the shared shelf.
    const auto file = writeTone(tmp.dir.getChildFile("fault_stretch_" + juce::Uuid().toString() + ".wav"), 4.0);
    AudioEngine::EngineAudioRegion region;
    region.regionId = "loop";
    region.trackId = "trk_1";
    region.filePath = file.getFullPathName().toStdString();
    region.startBeat = 0.0;
    region.lengthBeats = 8.0;
    region.loopOriginalBpm = 120.0;
    auto owner = TestFixtures::makeEngine();
    AudioEngine& engine = *owner;
    engine.prepareToPlay(kSR, 512);
    engine.setPrepareStretchesInBackground(true);
    engine.setBpm(120.0);
    engine.updateAudioRegions({region});   // decoded now, at its own tempo: no stretch, no fault spent
    REQUIRE(engine.getMemoryCounters().decodedFiles == 1);

    std::set<std::string> before;
    for (const auto& j : JobQueue::getSharedJobQueue().listJobs()) before.insert(j.jobId);
    {
        ScopedAllocationFaults refuse(1);  // the stretch's memory is refused on the job's worker
        engine.setBpm(100.0);
        engine.updateAudioRegions({region});
        CHECK(engine.getRegionStretchStatus("loop") == StretchStatus::Pending);
        REQUIRE(within(std::chrono::seconds(20), [&] {
            engine.installPreparedTimingRenders();
            return engine.getRegionStretchStatus("loop") == StretchStatus::Failed;
        }));
    }
    // The person and the agent read the reason in words, from the region and from the job.
    const auto said = engine.getRegionStretchStatusMessage("loop", 100.0);
    INFO(said);
    CHECK(said.find("ran out of memory") != std::string::npos);
    CHECK(engine.getRegionPreparedBuffer("loop") == nullptr);   // nothing half-made is played
    std::string jobError;
    for (const auto& j : JobQueue::getSharedJobQueue().listJobs())
        if (j.kind == "tempo_stretch" && !before.count(j.jobId)) jobError = j.error;
    INFO(jobError);
    CHECK(jobError.find("ran out of memory fitting this region to the song tempo") != std::string::npos);

    // The next edit does not ask for the same doomed stretch again.
    engine.updateAudioRegions({region});
    size_t stretchJobs = 0;
    for (const auto& j : JobQueue::getSharedJobQueue().listJobs())
        if (j.kind == "tempo_stretch" && !before.count(j.jobId)) ++stretchJobs;
    CHECK(stretchJobs == 1);
    CHECK(engine.getRegionStretchStatus("loop") == StretchStatus::Failed);
}

TEST_CASE("F53 s4: any job Windows refuses memory to fails with a sentence naming the job", "[f53][faults][jobs]") {
    JobQueue q;
    const auto id = q.enqueue("song_analysis", "Analyzing the song", 1,
        [](std::function<bool()>, std::function<void(float)>, std::string&, std::string&) -> bool {
            throw std::bad_alloc();      // what a real refusal throws, from deep inside the work
        });
    REQUIRE(within(std::chrono::seconds(5), [&] { return finished(snapshot(q, id)); }));
    const auto j = snapshot(q, id);
    INFO(j.error);
    CHECK(j.status == JobStatus::Failed);
    CHECK(j.error == "Tocco ran out of memory during \"Analyzing the song\" and stopped it. "
                     "Close other programs and try again.");
}

TEST_CASE("F53: a region built field by field starts at beat 0 and is 0 beats long, never stack garbage",
          "[f53][engine][defaults]") {
    // A Debug build fills fresh stack memory with 0xCC; build the region over exactly
    // that so the check is the same in every build (Release passed by luck before).
    alignas(AudioEngine::EngineAudioRegion) unsigned char raw[sizeof(AudioEngine::EngineAudioRegion)];
    std::fill(std::begin(raw), std::end(raw), static_cast<unsigned char>(0xCC));
    auto* region = new (raw) AudioEngine::EngineAudioRegion;  // default-initialised, as `EngineAudioRegion r;` is
    CHECK(region->startBeat == 0.0);
    CHECK(region->lengthBeats == 0.0);
    region->~EngineAudioRegion();
}