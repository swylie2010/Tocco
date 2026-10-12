/** F52 review regression: actual preview command versus imported playback.
 * Cost: two owned diagnostic WAVs and six worker preparations; no MainComponent/device.
 * About 1 second Release / 11 seconds Debug, with each wait bounded at 10 seconds.
 * Sixteen A4 attacks require full phrases to test interior and final beat positions;
 * that audio workload explains the Debug cost. Expectations are independent of the renderer.
 */
#pragma once
#include <engine/OfflineRenderService.h>
#include <state/CommandVocabulary.h>
#include "MessageDispatchProof.h"
namespace F52Parity {
using namespace MusiqueBox;
constexpr int rate = 44100;
/** Write a diagnostic four-bar phrase with attacks away from segment edges. */
inline juce::File phrase(const juce::File& dir) {
    const auto file = dir.getChildFile("phrase_100BPM_Am.wav");
    juce::AudioBuffer<float> audio(1, int(rate * 9.6)); audio.clear();
    for (int hit = 0; hit < 16; ++hit) {
        const int start = int((hit + 0.125) * 0.6 * rate);
        for (int n = 0; n < rate / 5; ++n) {
            const double envelope = std::min(1.0, n / (rate * 0.005))
                * std::min(1.0, (rate / 5 - n) / (rate * 0.01));
            audio.setSample(0, start + n, float(0.5 * envelope * std::sin(440.0 * n * juce::MathConstants<double>::twoPi / rate)));
        }
    }
    juce::WavAudioFormat format;
    std::unique_ptr<juce::AudioFormatWriter> writer(format.createWriterFor(new juce::FileOutputStream(file), rate, 1, 24, {}, 0));
    REQUIRE(writer != nullptr); REQUIRE(writer->writeFromAudioSampleBuffer(audio, 0, audio.getNumSamples()));
    return file;
}
/** Keep preparation off the message thread and exercise snapshot copying. */
inline std::shared_ptr<const LoopAuditionResult> preview(ProjectState& song, const juce::File& file, double start) {
    auto receipt = std::make_shared<std::shared_ptr<const LoopAuditionResult>>();
    AuditionLoopCommand command(file, start, rate, true, nullptr,
        [receipt](const Job&, std::shared_ptr<const LoopAuditionResult> result) { *receipt = std::move(result); });
    REQUIRE(command.execute(song));
    const double deadline = juce::Time::getMillisecondCounterHiRes() + 10000;
    while (!*receipt && juce::Time::getMillisecondCounterHiRes() < deadline) pumpProofMessages(10);
    REQUIRE(*receipt != nullptr); INFO((*receipt)->error); REQUIRE((*receipt)->ok);
    return std::move(*receipt);
}
/** Import through the real command; rendering runs in a bounded background job. */
inline OfflineRenderResult inserted(ProjectState song, const juce::File& file, double start) {
    Track track; track.id = "parity_track"; track.type = TrackType::Audio; song.tracks.push_back(track);
    ImportAudioFileCommand import(track.id, file.getFullPathName().toStdString(), start, "parity_region", 100, "apply");
    REQUIRE(import.execute(song)); REQUIRE(song.tracks[0].regions[0].lengthBeats == Catch::Approx(16.0));
    OfflineRenderParams params; params.startBeat = start; params.endBeat = start + 16; params.sampleRate = rate;
    auto result = std::make_shared<OfflineRenderResult>();
    auto& queue = JobQueue::getSharedJobQueue();
    const auto id = queue.enqueue("f52_parity_proof", "Render inserted phrase", 5,
        [song, params, result](auto, auto, std::string& error, std::string&) {
            *result = OfflineRenderService::renderToBuffer(song, params);
            error = result->errorMessage; return result->success;
        });
    const double deadline = juce::Time::getMillisecondCounterHiRes() + 10000;
    Job job;
    while (queue.getJob(id, job) && (job.status == JobStatus::Queued || job.status == JobStatus::Running)
        && juce::Time::getMillisecondCounterHiRes() < deadline) pumpProofMessages(10);
    INFO(job.error); REQUIRE(job.status == JobStatus::Done); REQUIRE(result->success);
    return std::move(*result);
}
/** Threshold short RMS windows, then group consecutive windows into attacks. */
inline std::vector<double> attacks(const juce::AudioBuffer<float>& audio) {
    std::vector<double> times;
    const int window = rate / 200;
    int lastActive = -rate;
    for (int n = 0; n + window <= audio.getNumSamples(); n += window) {
        if (audio.getRMSLevel(0, n, window) < 0.04f) continue;
        if (n - lastActive > rate / 10) times.push_back(double(n) / rate);
        lastActive = n;
    }
    return times;
}
/** Fractional positive zero crossings inside the first sustained attack. */
inline double pitch(const juce::AudioBuffer<float>& audio) {
    std::vector<double> crossings;
    for (int n = int(rate * 0.10); n < int(rate * 0.19); ++n) {
        const auto a = audio.getSample(0, n - 1), b = audio.getSample(0, n);
        if (a <= 0 && b > 0) crossings.push_back(n - 1 - a / (b - a));
    }
    REQUIRE(crossings.size() > 20);
    return (crossings.size() - 1) * rate / (crossings.back() - crossings.front());
}
/** Sixteen attacks, including the head and last beat, must survive either route. */
inline void compare(const juce::AudioBuffer<float>& a, const juce::AudioBuffer<float>& b, bool boundary, int semitones) {
    const auto previewAttacks = attacks(a), playbackAttacks = attacks(b);
    REQUIRE(previewAttacks.size() == 16); REQUIRE(playbackAttacks.size() == 16);
    for (int n = 0; n < 16; ++n) {
        const double expected = boundary && n >= 8 ? 4.0 + n - 8 + 0.125 : (n + 0.125) * 0.5;
        CHECK(std::abs(previewAttacks[n] - expected) <= 0.1);
        CHECK(std::abs(playbackAttacks[n] - expected) <= 0.1);
        CHECK(std::abs(previewAttacks[n] - playbackAttacks[n]) <= 0.02);
    }
    const double expectedPitch = 440.0 * std::pow(2.0, semitones / 12.0); // key match plus project +2
    CHECK(pitch(a) == Catch::Approx(expectedPitch).margin(2.0));
    CHECK(pitch(b) == Catch::Approx(expectedPitch).margin(2.0));
}
/** A preview proposal must not silently consent to a filename-derived tempo. */
inline void requireMatchingPolicy(const LoopAuditionResult& preview, ProjectState song, const juce::File& file) {
    CHECK(preview.preparation.transposing); CHECK_FALSE(preview.preparation.tempoOutOfRange);
    CHECK(bool(preview.metadata["tempo_confirmation_required"]));
    CHECK(preview.metadata["insertion_loop_bpm_policy"].toString() == "apply");
    CHECK(preview.preparation.statusLine.find("Preview proposes Match my song") != std::string::npos);
    Track track; track.id = "pending_track"; track.type = TrackType::Audio; song.tracks.push_back(track);
    ImportAudioFileCommand import(track.id, file.getFullPathName().toStdString(), 4, "pending_region");
    REQUIRE(import.execute(song));
    CHECK(import.getResultMessage().find("Filename suggests") != std::string::npos);
    CHECK(song.tracks[0].regions[0].loopOriginalBpm == 120.0);
    CHECK(song.tracks[0].regions[0].lengthBeats == Catch::Approx(19.2)); // no matching consent granted
}
/** Both maps last twelve seconds, but their interior beats differ. */
inline std::pair<juce::AudioBuffer<float>, juce::AudioBuffer<float>> cachePair(const juce::File& file) {
    auto engine = TestFixtures::makeEngine(); engine->prepareToPlay(rate, 512); engine->setBpm(120);
    AudioEngine::EngineAudioRegion region{}; region.startBeat = 0; region.regionId = "mapped"; region.trackId = "track";
    region.filePath = file.getFullPathName().toStdString(); region.lengthBeats = 16; region.loopOriginalBpm = 100;
    TempoMap first; first.events = {{"a", 0, 120}, {"b", 8, 60}};
    engine->setTempoMap(first); engine->updateAudioRegions({region});
    auto a = engine->getRegionPreparedBuffer(region.regionId);
    if (!a) throw std::runtime_error("First cache-proof region has no prepared audio: " + engine->getRegionStretchStatusMessage(region.regionId));
    TempoMap second; second.events = {{"a", 0, 60}, {"b", 4, 90}};
    engine->setTempoMap(second); engine->updateAudioRegions({region});
    auto b = engine->getRegionPreparedBuffer(region.regionId);
    if (!b) throw std::runtime_error("Changed cache-proof region has no prepared audio: " + engine->getRegionStretchStatusMessage(region.regionId));
    return {*a, *b};
}
/** Do the two cache preparations off the message thread; transfer their PCM out. */
inline auto backgroundCachePair(const juce::File& file) {
    using Pair = std::pair<juce::AudioBuffer<float>, juce::AudioBuffer<float>>;
    auto result = std::make_shared<Pair>(); auto& queue = JobQueue::getSharedJobQueue();
    const auto id = queue.enqueue("f52_cache_proof", "Prepare changed tempo map", 5,
        [file, result](auto, auto, auto&, auto&) { *result = cachePair(file); return true; });
    const double deadline = juce::Time::getMillisecondCounterHiRes() + 10000;
    Job job;
    while (queue.getJob(id, job) && (job.status == JobStatus::Queued || job.status == JobStatus::Running)
        && juce::Time::getMillisecondCounterHiRes() < deadline) pumpProofMessages(10);
    INFO(job.error); REQUIRE(job.status == JobStatus::Done);
    return std::move(*result);
}
} // namespace F52Parity
