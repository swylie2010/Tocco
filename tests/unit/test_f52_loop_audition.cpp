/** F52 loop preparation, cache/lifetime, Stop and archive regeneration proofs.
 * Cost: owned diagnostic media, heap engines/browser; no MainComponent or device.
 * Full 16-attack worker phrases dominate (~11 seconds Debug); see the parity helper. */
#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>
#include <engine/LoopAudition.h>
#include <engine/TimingRenderer.h>
#include <ui/LoopBrowserPanel.h>
#include "TestFixtures.h"
#include "LoopPreviewProof.h"
#include <cmath>
#include "AuditionLifetimeProof.h"
using namespace MusiqueBox;
TEST_CASE("F52 loop audition: full phrase measured and converted to actual output rate", "[f52][f52_audition]") {
    ProjectState song; song.bpm = 120.0;
    const auto file = juce::File::getCurrentWorkingDirectory().getChildFile("tests/fixtures/f52_packs/valid/loops/pulse.wav");
    auto result = renderLoopAudition(file, song, 0.0, 48000);
    INFO(result.error); REQUIRE(result.ok);
    CHECK(result.audio->getNumSamples() == 4800); // 0.1 seconds, source is 8 kHz
    CHECK(double(result.metadata["rms"]) > 0.01);
    const auto trim = float(result.metadata["audition_trim_db"]);
    CHECK(result.audio->getMagnitude(0, result.audio->getNumSamples()) * juce::Decibels::decibelsToGain(trim) <= 0.501188f);
    CHECK(double(result.metadata["insertion_trim_db"]) == 0.0);
    CHECK_FALSE(renderLoopAudition(file, song, 0.0, 48000, [] { return true; }).ok);
    CHECK_FALSE(renderLoopAudition(file, song, -1.0, 48000).ok);
}
TEST_CASE("F52 loop audition: Stop before completion cannot resurrect a hidden audition", "[f52][f52_audition]") {
    ProjectState song; auto engine = TestFixtures::makeEngine(); engine->previews().prepare(48000, 256);
    LoopBrowserPanel browser(song, *engine);
    const auto file = juce::File::getCurrentWorkingDirectory().getChildFile("tests/fixtures/f52_packs/valid/loops/pulse.wav");
    browser.previewLoop(file); browser.stopPreview();
    const double deadline = juce::Time::getMillisecondCounterHiRes() + 3000.0;
    auto& queue = JobQueue::getSharedJobQueue();
    while (queue.getBusyCount() > 0 && juce::Time::getMillisecondCounterHiRes() < deadline)
        pumpProofMessages(10);
    REQUIRE(queue.getBusyCount() == 0);
    pumpProofMessages(50);
    CHECK_FALSE(browser.isPreviewActive()); CHECK(engine->previews().state().kind == PreviewKind::None);
    CHECK(song.tracks.empty());
}

// Cache eviction or moving an archive must regenerate the same edited take.
// Three seconds of synthetic pitched transients exercise phase randomisation;
// no filesystem, engine, worker, or live recording is involved.
TEST_CASE("F52 archive: timing regeneration preserves every sample", "[f52][f52_timing_identity]") {
    auto source = std::make_shared<juce::AudioBuffer<float>>(2, 96000);
    for (int c = 0; c < 2; ++c)
        for (int i = 0; i < source->getNumSamples(); ++i)
            source->setSample(c, i, float(0.2 * std::exp(-(i % 12000) / 2500.0)
                * std::sin((220.0 + 110.0 * c) * i * juce::MathConstants<double>::twoPi / 48000.0)));
    TimingRenderRequest request;
    request.source = source; request.fileRate = 48000; request.semitones = -4;
    request.segments = {{0, 24000, 0, 72000}, {24000, 72000, 72000, 72000}};
    const auto before = renderTimingMap(request);
    REQUIRE(before.buffer != nullptr);
    request.cacheKey = "relocated/archive/recorded_audio/take.wav";
    const auto after = renderTimingMap(request);
    REQUIRE(after.buffer != nullptr);
    REQUIRE(before.buffer->getNumSamples() == 144000);
    REQUIRE(after.buffer->getNumSamples() == before.buffer->getNumSamples());
    CHECK(before.buffer->getMagnitude(0, 144000) > 0.01f);
    float worst = 0.0f;
    for (int c = 0; c < 2; ++c)
        for (int i = 0; i < 144000; ++i)
            worst = std::max(worst, std::abs(before.buffer->getSample(c, i) - after.buffer->getSample(c, i)));
    CHECK(worst == 0.0f);
}

// Two 0.1-second owned diagnostic loops; no MainComponent or audio device.
TEST_CASE("F52 audition: retained job history releases loop PCM after Stop", "[f52][f52_audition_lifetime]") {
    for (const bool earlyStop : {false, true}) {
        ProjectState song; PreviewOwner owner; owner.prepare(44100, 256);
        auto probe = std::make_shared<AuditionLifetimeProbe<LoopAuditionResult>>();
        const auto file = juce::File::getCurrentWorkingDirectory().getChildFile("tests/fixtures/f52_packs/valid/loops/pulse.wav");
        AuditionLoopCommand command(file, 0, 44100, false, &owner, keepAuditionReceipt(probe));
        REQUIRE(command.execute(song));
        if (earlyStop) owner.stopAll();
        requireAuditionReleased(command.getCreatedId(), owner, probe, earlyStop);
    }
}

#include "LoopAuditionParityProof.h"
TEST_CASE("F52 audition: preview and insertion preserve mapped attacks and global pitch", "[f52][f52_audition_parity]") {
    const auto dir = juce::File::getSpecialLocation(juce::File::tempDirectory)
        .getNonexistentChildFile("Tocco-F52-preview-parity", "", false);
    REQUIRE(dir.createDirectory().wasOk());
    const auto file = F52Parity::phrase(dir);
    for (const bool boundary : {false, true}) {
        CAPTURE(boundary);
        ProjectState song; song.bpm = 120; song.keyRoot = boundary ? "C" : "A"; song.keyScale = "minor"; song.projectTranspose = 2;
        song.projectFilePath = dir.getChildFile("proof.tocco").getFullPathName().toStdString();
        song.tempoMap.events = {{"first", 0, 120}, {"second", 12, boundary ? 60.0 : 120.0}};
        const auto preview = F52Parity::preview(song, file, 4);
        const auto inserted = F52Parity::inserted(song, file, 4);
        const int expectedFrames = (boundary ? 12 : 8) * F52Parity::rate;
        CHECK(preview->audio->getNumSamples() == expectedFrames);
        REQUIRE(inserted.buffer.getNumSamples() == expectedFrames);
        F52Parity::requireMatchingPolicy(*preview, song, file);
        CHECK(double(preview->metadata["semitones"]) == (boundary ? 5.0 : 2.0));
        F52Parity::compare(*preview->audio, inserted.buffer, boundary, boundary ? 5 : 2);
    }
    CHECK(dir.deleteRecursively());
}

// One additional owned diagnostic phrase; same heap engine, two worker preparations.
TEST_CASE("F52 audition: equal-duration tempo edits cannot reuse old interior attacks", "[f52][f52_audition_cache]") {
    const auto dir = juce::File::getSpecialLocation(juce::File::tempDirectory)
        .getNonexistentChildFile("Tocco-F52-map-cache", "", false);
    REQUIRE(dir.createDirectory().wasOk());
    const auto pair = F52Parity::backgroundCachePair(F52Parity::phrase(dir));
    REQUIRE(pair.first.getNumSamples() == 12 * F52Parity::rate);
    REQUIRE(pair.second.getNumSamples() == 12 * F52Parity::rate);
    const auto first = F52Parity::attacks(pair.first), second = F52Parity::attacks(pair.second);
    REQUIRE(first.size() == 16); REQUIRE(second.size() == 16);
    for (int n = 0; n < 16; ++n) {
        const double expectedFirst = n < 8 ? (n + 0.125) * 0.5 : 4.0 + n - 8 + 0.125;
        const double expectedSecond = n < 4 ? n + 0.125 : 4.0 + (n - 4 + 0.125) * 2.0 / 3.0;
        CHECK(std::abs(first[n] - expectedFirst) <= 0.1);
        CHECK(std::abs(second[n] - expectedSecond) <= 0.1);
    }
    CHECK(dir.deleteRecursively());
}
