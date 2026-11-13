/**
 * Hearing H4 -- Tocco says how a take was sung: phrases, level, breaks, long notes, entries.
 *
 * WHY: words and notes say what was sung; an arranger answers how it was sung. These tests plant
 * each thing the reading claims to find, at a known time, and check it is found there and nowhere
 * else. All audio is synthetic; none of Sowily's audio is used.
 */
#include <catch2/catch_test_macros.hpp>
#include <engine/DeliveryReading.h>
#include <engine/JobQueue.h>
#include <state/PitchTakeJobs.h>
#include <state/StateModels.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_events/juce_events.h>

#include <chrono>
#include <cmath>
#include <thread>

using namespace MusiqueBox;

namespace {
constexpr double kHop = 512.0 / 44100;

/** One planted sound: from..to seconds, at `db`, pitch `midi` (0 = no pitch), vibrato cents each way. */
struct Plant { double from, to, db, midi, vibratoCents = 0; };

/** Frames and levels on the analysis grid for `plants`; silence (-90 dB) elsewhere. */
void plant(const std::vector<Plant>& plants, double seconds, std::vector<PitchFrame>& frames, std::vector<float>& db) {
    for (double t = 0; t < seconds; t += kHop) {
        PitchFrame f; f.timeSec = t; float level = -90;
        for (const auto& p : plants) {
            if (t < p.from || t >= p.to) continue;
            level = static_cast<float>(p.db);
            if (p.midi > 0) {
                const double m = p.midi + p.vibratoCents / 100 * std::sin(2 * juce::MathConstants<double>::pi * 5.5 * t);
                f.f0Hz = static_cast<float>(440.0 * std::pow(2.0, (m - 69) / 12.0)); f.confidence = 0.95f;
            }
        }
        frames.push_back(f); db.push_back(level);
    }
}

/** A clock for a take that starts at the song's beat 0, at a steady 120 BPM, 4 beats a bar. */
DeliveryClock steady120() {
    DeliveryClock c;
    c.beatAt = [](double s) { return s * 2; };
    c.secondAt = [](double b) { return b / 2; };
    return c;
}

bool has(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }
} // namespace

TEST_CASE("H4: each phrase's level, its breaks, its long notes and its entry are found where they were planted", "[hearing][h4]") {
    std::vector<PitchFrame> frames; std::vector<float> db;
    plant({
        {2.0, 3.5, -20, 64, 40},                  // phrase 1: usual level; a long note with vibrato
        {5.0, 5.6, -12, 67}, {5.6, 5.7, -12, 0},  // phrase 2: pushed, the pitch drops out for 100 ms...
        {5.7, 6.5, -12, 67},                      // ...while the voice keeps sounding
        {8.06, 9.0, -28, 62},                     // phrase 3: held back, comes in 60 ms late, held straight
    }, 10, frames, db);
    const auto notes = PitchAnalyzer::segmentNotes(frames, 44100, 512);
    const auto reading = readDelivery(frames, db, kHop, notes, steady120());

    REQUIRE(reading.phrases.size() == 3);
    CHECK(std::abs(reading.phrases[0].start - 2.0) < 0.02);
    CHECK(std::abs(reading.phrases[0].againstTypicalDb) < 0.5);
    CHECK(reading.phrases[1].againstTypicalDb > 7);
    CHECK(reading.phrases[2].againstTypicalDb < -7);
    CHECK(reading.phrases[0].entry == "comes in on bar 2 beat 1 (within 20 ms)");
    CHECK(has(reading.phrases[2].entry, "ms after bar 5 beat 1"));

    const auto text = deliveryText(reading);
    INFO(text);
    CHECK(has(text, "Phrase 1, 0:02.0 to "));
    CHECK(has(text, ": at its usual level"));
    CHECK(has(text, "Phrase 2, 0:05.0 to "));
    CHECK(has(text, ": pushes, +"));
    CHECK(has(text, "Phrase 3, 0:08.1 to "));             // planted at 8.06 s; times round to the tenth
    CHECK(has(text, ": holds back, -"));
    CHECK(has(text, "1 break (the pitch drops out while the voice keeps sounding")); // planted 100 ms inside phrase 2
    CHECK(has(text, "at 0:05.6 for "));                   // R38 N40: counted on one line, its time and length named
    // Planted: 40 cents each way, 5.5 swings a second. A few cents or a fraction of a swing off is a fair reading.
    bool vibratoFound = false;
    for (const auto& m : reading.moments) {
        const auto at = m.what.find("with vibrato about ");
        if (at == std::string::npos) continue;
        vibratoFound = true;
        const double width = std::stod(m.what.substr(at + 19));
        const double rate = std::stod(m.what.substr(m.what.find("each way, ") + 10));
        CHECK(std::abs(m.sec - 2.0) < 0.05);
        CHECK(std::abs(width - 40) <= 5);
        CHECK(std::abs(rate - 5.5) <= 0.6);
    }
    CHECK(vibratoFound);
    CHECK(has(text, "held straight"));
    int breaks = 0;
    for (const auto& m : reading.moments) if (has(m.what, "drops out")) {
        ++breaks; CHECK(std::abs(m.sec - 5.6) < 0.03);
        const double ms = std::stod(m.what.substr(m.what.find("for ") + 4));
        CHECK(std::abs(ms - 100) <= 2 * 1000 * kHop);     // within two analysis steps (about 23 ms)
    }
    CHECK(breaks == 1);                                   // the silences between phrases are not breaks
}

TEST_CASE("H4: with no place in the song, entries are not measured and the reading says why", "[hearing][h4]") {
    std::vector<PitchFrame> frames; std::vector<float> db;
    plant({{1.0, 2.0, -20, 60}}, 3, frames, db);
    DeliveryClock unknown; unknown.whyUnknown = "This take is looped.";
    const auto text = deliveryText(readDelivery(frames, db, kHop, {}, unknown));
    CHECK(has(text, "Entries against the beat: not measured. This take is looped."));
    CHECK_FALSE(has(text, "comes in"));
    CHECK(has(deliveryText(readDelivery({}, {}, kHop, {}, unknown)), "No phrases found"));
}

TEST_CASE("H4: hear_delivery reads a real file through the job, and its entries follow the region's place", "[hearing][h4]") {
    juce::ScopedJuceInitialiser_GUI gui;
    const auto dir = juce::File::getCurrentWorkingDirectory().getChildFile("tests/temp").getNonexistentChildFile("tocco_h4", "");
    REQUIRE(dir.createDirectory());
    // Two sung phrases: 1.0-2.0 s and 3.0-4.0 s, a 220 Hz tone, quiet then loud.
    const double rate = 16000;
    juce::AudioBuffer<float> audio(1, static_cast<int>(5 * rate));
    audio.clear();
    for (int i = 0; i < audio.getNumSamples(); ++i) {
        const double t = i / rate;
        const double gain = (t >= 1 && t < 2) ? 0.1 : (t >= 3 && t < 4) ? 0.4 : 0;
        audio.setSample(0, i, static_cast<float>(gain * std::sin(2 * juce::MathConstants<double>::pi * 220 * t)));
    }
    const auto file = dir.getChildFile("line.wav");
    {
        juce::WavAudioFormat wav;
        std::unique_ptr<juce::AudioFormatWriter> w(wav.createWriterFor(new juce::FileOutputStream(file), rate, 1, 16, {}, 0));
        REQUIRE(w);
        w->writeFromAudioSampleBuffer(audio, 0, audio.getNumSamples());
    }
    ProjectState song;
    song.projectFilePath = dir.getChildFile("song.tocco").getFullPathName().toStdString();
    song.bpm = 120;
    Track track; track.id = "t1"; track.name = "Vocal"; track.type = TrackType::Audio;
    Region region; region.id = "r1"; region.type = RegionType::Audio; region.lengthBeats = 10; region.startBeat = 4;   // bar 2
    region.fileReference = "line.wav";
    Take take; take.takeId = "take_1"; take.fileReference = "line.wav"; take.source = TakeSource::Recorded;
    region.takes.push_back(take); region.activeTakeId = "take_1";
    track.regions.push_back(region); song.tracks.push_back(track);

    auto run = [&](const ProjectState& s) {
        std::string error;
        const auto id = enqueueDeliveryReading(s, "r1", "", nullptr, error);
        INFO(error);
        REQUIRE_FALSE(id.empty());
        Job job;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::minutes(2);
        while (std::chrono::steady_clock::now() < deadline) {
            if (JobQueue::getSharedJobQueue().getJob(id, job) && job.status != JobStatus::Queued && job.status != JobStatus::Running) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        INFO(job.error);
        REQUIRE(job.status == JobStatus::Done);
        return job.resultRef;
    };
    const auto text = run(song);
    INFO(text);
    CHECK(has(text, "Phrase 1, 0:01.0"));
    CHECK(has(text, "holds back"));
    CHECK(has(text, "Phrase 2, 0:03.0"));   // the louder of two is the typical one, so it reads as usual
    CHECK(has(text, "at its usual level"));
    // The region starts at beat 4 and the take's 1.0 s is 2 beats later: bar 2 beat 3.
    CHECK(has(text, "comes in on bar 2 beat 3"));
    CHECK(has(text, "Source: take take_1, sha256 "));

    song.tracks[0].regions[0].loopEnabled = true;
    CHECK(has(run(song), "Entries against the beat: not measured."));
    dir.deleteRecursively();
}
