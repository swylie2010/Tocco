/* ---------------------------------------------------------------------------
   F53 s3 -- Room for the Song: admit before you allocate, and write an export
   as it is made.

   WHAT THIS FILE PROVES (spec §Stage 3, clause by clause).
   1. A hostile header is refused by ARITHMETIC before any audio is allocated:
      3 billion frames, 200 channels, no audio at all -- each by its own code.
   2. A WAV cut short on disk (an interrupted copy) is refused by name. JUCE would
      otherwise pad the missing half with silence and the job would "succeed".
      The intact file passes the same door.
   3. Memory: a job that would leave less than the reserve is refused with the
      bytes named; a machine that will not report its memory is NOT refused
      (unknown is not zero). A job holding six copies is charged for six.
   4. The real jobs go through the door: the timing-waveform job, the frequency
      split, song analysis and the audition check all refuse the cut-short file
      with the door's sentence, not a quiet success.
   5. Render-to-memory stops before allocating when the song would not fit its
      512 MB working budget, and says what to do instead.
   6. Export to a file no longer holds the whole song: the result carries no
      buffer, yet the file is sample-for-sample the in-memory render.
   7. A disk without room is refused before writing; one with room is not.

   COST (Rule 28). Writes three WAVs of at most 2 s (< 1 MB) to a private temp
   folder deleted at the end of each case. Measured addition: well under 1 s.
   --------------------------------------------------------------------------- */

#include <catch2/catch_test_macros.hpp>
#include <engine/MediaAdmission.h>
#include <engine/OfflineRenderService.h>
#include <engine/ResourceReport.h>
#include <engine/AuditionFile.h>
#include <engine/SongAnalyzer.h>
#include <engine/StemSeparator.h>
#include <engine/TimingAnalysisJobs.h>
#include <state/StateModels.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <chrono>
#include <memory>
#include <string>
#include <thread>

using namespace MusiqueBox;

namespace {

constexpr double kSR = 48000.0;

struct TempFolder {
    juce::File dir;
    TempFolder() {
        dir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                  .getChildFile("tocco_f53_admit_" + juce::Uuid().toString());
        dir.createDirectory();
    }
    ~TempFolder() { dir.deleteRecursively(); }
};

/** A header with whatever claims the test gives it, and no audio behind it. */
struct ClaimingReader : juce::AudioFormatReader {
    ClaimingReader(int64_t frames, unsigned channels, double rate = kSR)
        : juce::AudioFormatReader(nullptr, "Claimed header") { // not WAV/AIFF: no size check
        lengthInSamples = frames;
        numChannels = channels;
        sampleRate = rate;
        bitsPerSample = 16;
    }
    bool readSamples(int* const*, int, int, juce::int64, int) override { return false; }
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

/** Keep the first half of the file: the header still claims the whole length. */
juce::File cutInHalf(const juce::File& from, const juce::File& to) {
    juce::MemoryBlock all;
    REQUIRE(from.loadFileAsData(all));
    REQUIRE(to.replaceWithData(all.getData(), all.getSize() / 2));
    return to;
}

std::unique_ptr<juce::AudioFormatReader> open(const juce::File& f) {
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    return std::unique_ptr<juce::AudioFormatReader>(formats.createReaderFor(f));
}

WholeDecodeLimits roomy() {
    WholeDecodeLimits l;
    l.commitAvailable = 64ull * kGiB;
    l.commitReserveBytes = kGiB;
    return l;
}

ProjectState songOf(const juce::File& f, double lengthBeats) {
    ProjectState project;
    project.bpm = 120.0;
    project.projectFilePath = f.getParentDirectory().getChildFile("f53_admit.tocco").getFullPathName().toStdString();
    Track track;
    track.id = "trk_1";
    track.name = "Tone";
    track.type = TrackType::Audio;
    Region r;
    r.id = "rgn_1";
    r.type = RegionType::Audio;
    r.fileReference = f.getFullPathName().toStdString();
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

} // namespace

TEST_CASE("F53 s3: a hostile header is refused by arithmetic, each by its own code", "[f53][admission]") {
    const auto f = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("claims.wav"); // never created
    ClaimingReader huge(3'000'000'000LL, 2);
    ClaimingReader wide(48'000, 200);
    ClaimingReader empty(0, 2);
    CHECK(admitWholeDecode(&huge, f, "analyse its timing", roomy()).code == "media_too_long");
    CHECK(admitWholeDecode(&wide, f, "analyse its timing", roomy()).code == "media_too_many_channels");
    CHECK(admitWholeDecode(&empty, f, "analyse its timing", roomy()).code == "media_empty");
    CHECK(admitWholeDecode(nullptr, f, "analyse its timing", roomy()).code == "media_unreadable");
    const auto said = admitWholeDecode(&wide, f, "analyse its timing", roomy()).sentence;
    CHECK(said.find("'claims.wav'") != std::string::npos);
    CHECK(said.find("200 channels") != std::string::npos);
    CHECK(said.find("analyse its timing") != std::string::npos);
}

TEST_CASE("F53 s3: a WAV cut short on disk is refused; the intact file is admitted", "[f53][admission]") {
    TempFolder tmp;
    const auto whole = writeTone(tmp.dir.getChildFile("whole.wav"), 2.0);
    const auto cut = cutInHalf(whole, tmp.dir.getChildFile("cut.wav"));
    auto wholeReader = open(whole);
    auto cutReader = open(cut);
    REQUIRE(cutReader != nullptr);
    // The trap this closes: the cut file's header still claims the full 2 s.
    CHECK(cutReader->lengthInSamples == wholeReader->lengthInSamples);
    CHECK(admitWholeDecode(wholeReader.get(), whole, "split it", roomy()).admitted());
    const auto verdict = admitWholeDecode(cutReader.get(), cut, "split it", roomy());
    CHECK(verdict.code == "media_truncated");
    CHECK(verdict.sentence.find("'cut.wav' is cut short") != std::string::npos);
}

TEST_CASE("F53 s3: memory is checked against the reserve; unknown never refuses; copies count", "[f53][admission]") {
    const auto f = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("song.wav"); // never created
    ClaimingReader fiveMinutes(static_cast<int64_t>(kSR * 300), 2); // 115.2 MB as floats
    WholeDecodeLimits tight;
    tight.commitReserveBytes = kGiB;
    tight.commitAvailable = kGiB + 100 * kMiB;
    const auto low = admitWholeDecode(&fiveMinutes, f, "analyse it", tight);
    CHECK(low.code == "media_low_memory");
    CHECK(low.neededBytes == 115'200'000ull);
    CHECK(low.sentence.find("110 MB") != std::string::npos);
    CHECK(low.sentence.find("'song.wav'") != std::string::npos);

    WholeDecodeLimits unknown = tight;
    unknown.commitAvailable.reset();
    CHECK(admitWholeDecode(&fiveMinutes, f, "analyse it", unknown).admitted());

    WholeDecodeLimits six = roomy();
    six.copiesHeld = 6;
    CHECK(admitWholeDecode(&fiveMinutes, f, "split it", six).neededBytes == 6 * 115'200'000ull);
}

TEST_CASE("F53 s3: the real jobs refuse a cut-short file with the door's sentence", "[f53][admission]") {
    TempFolder tmp;
    const auto cut = cutInHalf(writeTone(tmp.dir.getChildFile("whole.wav"), 2.0), tmp.dir.getChildFile("cut.wav"));

    SECTION("frequency split") {
        const auto res = StemSeparator::separateAudioFile(cut, tmp.dir.getChildFile("stems"));
        CHECK_FALSE(res.success);
        CHECK(res.refusalReason.find("is cut short") != std::string::npos);
    }
    SECTION("audition check") {
        AuditionFileMeasure m;
        std::string error;
        CHECK_FALSE(measureAuditionFile(cut, m, error));
        CHECK(error.find("is cut short") != std::string::npos);
    }
    SECTION("song analysis") {
        std::string whyNot;
        const auto data = SongAnalyzer::analyzeAudioFile(cut.getFullPathName().toStdString(), nullptr, nullptr, nullptr, &whyNot);
        CHECK_FALSE(data.hasAnalysis);
        CHECK(whyNot.find("is cut short") != std::string::npos);
    }
    SECTION("timing waveform job") {
        auto box = std::make_shared<WaveformMailbox>();
        REQUIRE_FALSE(enqueueTimingWaveform(cut.getFullPathName().toStdString(), box).empty());
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
        bool finished = false;
        while (!finished && std::chrono::steady_clock::now() < deadline) {
            { std::lock_guard<std::mutex> lock(box->mutex); finished = box->finished; }
            if (!finished) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        std::lock_guard<std::mutex> lock(box->mutex);
        REQUIRE(box->finished);
        CHECK_FALSE(box->ok);
        CHECK(box->error.find("is cut short") != std::string::npos);
    }
}

TEST_CASE("F53 s3: render-to-memory refuses a song over its working budget before allocating", "[f53][admission]") {
    ProjectState song;
    song.bpm = 120.0;
    OfflineRenderParams params;
    params.startBeat = 0.0;
    params.endBeat = 2200.0; // 1100 s: inside the 20-minute ceiling
    params.sampleRate = 192000; // 1100 s x 192 kHz x 2 ch x 4 B = 1.69 GB > 512 MB
    const auto started = std::chrono::steady_clock::now();
    const auto res = OfflineRenderService::renderToBuffer(song, params);
    const auto took = std::chrono::steady_clock::now() - started;
    CHECK_FALSE(res.success);
    CHECK(res.errorMessage.find("512 MB") != std::string::npos);
    CHECK(res.errorMessage.find("shorter") != std::string::npos);
    CHECK(res.buffer.getNumSamples() == 0);
    // Refused by arithmetic, not after rendering 18 minutes of audio.
    CHECK(took < std::chrono::seconds(5));
}

TEST_CASE("F53 s3: export writes as it goes -- no whole-song buffer, same samples", "[f53][admission]") {
    TempFolder tmp;
    const auto tone = writeTone(tmp.dir.getChildFile("tone.wav"), 2.0);
    const auto song = songOf(tone, 4.0);
    OfflineRenderParams params;
    params.endBeat = 4.0;
    params.sampleRate = static_cast<int>(kSR);
    const auto inMemory = OfflineRenderService::renderToBuffer(song, params);
    REQUIRE(inMemory.success);
    REQUIRE(inMemory.peakMagnitude > 0.1f);

    const auto out = tmp.dir.getChildFile("export.wav");
    const auto toFile = OfflineRenderService::renderToFile(song, params, out.getFullPathName().toStdString(), 32, "wav");
    REQUIRE(toFile.success);
    CHECK(toFile.buffer.getNumSamples() == 0);   // nothing held
    CHECK(toFile.numSamples == inMemory.numSamples);
    CHECK(toFile.peakMagnitude == inMemory.peakMagnitude);

    auto reader = open(out);
    REQUIRE(reader != nullptr);
    REQUIRE(reader->lengthInSamples == inMemory.numSamples);
    juce::AudioBuffer<float> back(2, static_cast<int>(reader->lengthInSamples));
    REQUIRE(reader->read(&back, 0, back.getNumSamples(), 0, true, true));
    float worst = 0.0f;
    for (int ch = 0; ch < 2; ++ch)
        for (int i = 0; i < back.getNumSamples(); ++i)
            worst = std::max(worst, std::abs(back.getSample(ch, i) - inMemory.buffer.getSample(ch, i)));
    CHECK(worst == 0.0f);
}

TEST_CASE("F53 review: memory running out part-way through a split leaves no stems behind", "[f53][admission]") {
    // The job queue catches std::bad_alloc, so only the staging folder's own
    // clean-up stands between a half-made split and the disk. Thrown from the
    // cancel check on the third chunk, so all four stems are part-written.
    TempFolder tmp;
    const auto mix = writeTone(tmp.dir.getChildFile("mix.wav"), 2.0); // ~6 chunks
    const auto stems = tmp.dir.getChildFile("stems");
    int checks = 0;
    auto failOnThird = [&checks]() -> bool { if (++checks == 3) throw std::bad_alloc(); return false; };

    REQUIRE_THROWS_AS(StemSeparator::separateAudioFile(mix, stems, kSR, failOnThird), std::bad_alloc);
    REQUIRE(checks == 3);
    CHECK(stems.findChildFiles(juce::File::findFilesAndDirectories, true, "*", juce::File::FollowSymlinks::no).isEmpty());
}

TEST_CASE("F53 s3: a disk without room is refused before writing", "[f53][admission]") {
    TempFolder tmp;
    const auto target = tmp.dir.getChildFile("big.wav");
    CHECK(storageRefusal(target, 1024, kStorageSpareBytes).empty());
    const auto refused = storageRefusal(target, 1ull << 60, kStorageSpareBytes); // an exabyte
    CHECK(refused.find("'big.wav' needs about") != std::string::npos);
    CHECK(refused.find("did not start writing") != std::string::npos);
    CHECK_FALSE(target.exists());
}
