/*
==============================================================================
    test_r20_sitting1_render_parity.cpp
    Milestone R20 Sitting 1 — Every render is the real render.

    Rule 25: the expected values below are computed from the tempo map by hand,
    the way a musician would read it off the page, and never from the code under
    test.

        beats 0 -> 4 at 120 BPM  =  4 * 60/120  =  2.000 s
        beats 4 -> 8 at  60 BPM  =  4 * 60/60   =  4.000 s
                                                   -------
        a render of beats 0 -> 8                =  6.000 s

    Both assertions must go red if the syncProjectGlobalState call is removed
    from OfflineRenderService::renderToBuffer: the render reverts to a flat
    120 BPM and comes out 4.000 s, and the master limiter is never installed so
    the peak stays where the source put it.
==============================================================================
*/

#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>
#include <state/StateModels.h>
#include <engine/OfflineRenderService.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <cmath>

using namespace MusiqueBox;

namespace {

constexpr int kSampleRate = 44100;
constexpr int kRenderBlockSize = 512; // OfflineRenderService writes in 512-sample blocks.

/** Seconds of source audio: comfortably longer than the 6.000 s the tempo map
    asks for, so a short file can never be the reason a render is short. */
constexpr double kSourceSeconds = 8.0;

float dbToGain(float db) { return std::pow(10.0f, db / 20.0f); }

/** A full-scale 220 Hz tone. Peaks at 1.0, which is 0 dBFS, so a master limiter
    set to -6 dBFS has something to do. */
std::string writeFullScaleTone(const juce::File& dir) {
    juce::File wav = dir.getChildFile("r20_s1_source.wav");
    int numSamples = static_cast<int>(kSourceSeconds * kSampleRate);

    juce::WavAudioFormat wavFormat;
    std::unique_ptr<juce::AudioFormatWriter> writer(wavFormat.createWriterFor(
        new juce::FileOutputStream(wav), kSampleRate, 1, 16, {}, 0));
    REQUIRE(writer != nullptr);

    juce::AudioBuffer<float> buf(1, numSamples);
    for (int s = 0; s < numSamples; ++s) {
        buf.setSample(0, s, std::sin(2.0f * juce::MathConstants<float>::pi * 220.0f
                                     * static_cast<float>(s) / kSampleRate));
    }
    writer->writeFromAudioSampleBuffer(buf, 0, numSamples);
    writer.reset();
    return wav.getFullPathName().toStdString();
}

/** 8 beats of audio, a tempo change from 120 to 60 BPM at beat 4, and nothing
    else. The master chain is added by the caller so the same fixture serves the
    with-limiter and without-limiter cases. */
ProjectState makeTempoChangeProject(const std::string& wavPath) {
    ProjectState project;
    project.bpm = 120.0;
    // R22: a project is a folder, and audio is resolved relative to it. This
    // fixture had no folder at all, so after R22 its own source file resolved to
    // nothing and the render was silent. Naming the folder the .wav is already in
    // restores the precondition; not one assertion below changed.
    project.projectFilePath = juce::File(juce::String(wavPath)).getParentDirectory()
                                  .getChildFile("r20_s1.tocco").getFullPathName().toStdString();

    project.tempoMap.events.push_back(TempoEvent{"tmp_1", 0.0, 120.0, TempoCurveType::Step});
    project.tempoMap.events.push_back(TempoEvent{"tmp_2", 4.0, 60.0, TempoCurveType::Step});
    project.tempoMap.sortEvents();

    Track track;
    track.id = "trk_1";
    track.name = "Tone";
    track.type = TrackType::Audio;
    track.volumeDb = 0.0f;
    track.pan = 0.0f;

    Region region;
    region.id = "rgn_1";
    region.type = RegionType::Audio;
    region.name = "Tone Region";
    region.startBeat = 0.0;
    region.lengthBeats = 8.0;
    region.fileReference = wavPath;

    Take take;
    take.takeId = "take_1";
    take.fileReference = wavPath;
    region.takes.push_back(take);
    region.activeTakeId = "take_1";

    track.regions.push_back(region);
    project.tracks.push_back(track);
    return project;
}

InsertEffect makeMasterLimiter(float ceilingDb) {
    InsertEffect limiter;
    limiter.id = "fx_master_limiter";
    limiter.type = EffectType::Limiter;
    limiter.limiterCeiling = ceilingDb;
    limiter.limiterRelease = 100.0f;
    return limiter;
}

} // namespace

TEST_CASE("R20 Sitting 1 - the offline render carries the tempo map and the master chain",
          "[r20][sitting1][render]") {
    juce::File tempDir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                             .getChildFile("ToccoTest_R20_Sitting1");
    if (tempDir.exists()) tempDir.deleteRecursively();
    tempDir.createDirectory();

    std::string wavPath = writeFullScaleTone(tempDir);
    ProjectState project = makeTempoChangeProject(wavPath);

    OfflineRenderParams params;
    params.startBeat = 0.0;
    params.endBeat = 8.0;
    params.sampleRate = kSampleRate;

    SECTION("The tempo change is in the render: 8 beats last 6.000 seconds") {
        OfflineRenderResult res = OfflineRenderService::renderToBuffer(project, params);
        REQUIRE(res.success);

        double renderedSeconds = static_cast<double>(res.numSamples) / kSampleRate;
        double oneBlock = static_cast<double>(kRenderBlockSize) / kSampleRate;

        // 6.000 s is read off the tempo map by hand (see the header comment),
        // not computed by anything this test calls.
        REQUIRE(std::abs(renderedSeconds - 6.000) <= oneBlock);

        // And it is not the flat-120 answer, which is what a render that never
        // received the tempo map produces.
        REQUIRE(std::abs(renderedSeconds - 4.000) > oneBlock);
    }

    SECTION("The master limiter is in the render: a 0 dBFS source lands at or below -6 dBFS") {
        // First without the limiter, to establish that this source really does
        // exceed the ceiling. Without this, the assertion below would also pass
        // on a silent render.
        OfflineRenderResult dry = OfflineRenderService::renderToBuffer(project, params);
        REQUIRE(dry.success);
        REQUIRE(dry.peakMagnitude > dbToGain(-6.0f));

        ProjectState limited = project;
        limited.masterInserts.push_back(makeMasterLimiter(-6.0f));

        OfflineRenderResult wet = OfflineRenderService::renderToBuffer(limited, params);
        REQUIRE(wet.success);
        REQUIRE(wet.peakMagnitude <= dbToGain(-6.0f) + 1.0e-4f);
    }

    SECTION("A stem rendered without the master chain is unchanged by a master limiter") {
        // includeMasterChain == false is what stem export asks for. Adding a
        // master limiter must not move a single sample of that stem.
        OfflineRenderParams stemParams = params;
        stemParams.includeMasterChain = false;

        OfflineRenderResult plain = OfflineRenderService::renderToBuffer(project, stemParams);
        REQUIRE(plain.success);

        ProjectState limited = project;
        limited.masterInserts.push_back(makeMasterLimiter(-6.0f));
        limited.masterVolumeDb = -12.0f;

        OfflineRenderResult withMaster = OfflineRenderService::renderToBuffer(limited, stemParams);
        REQUIRE(withMaster.success);

        REQUIRE(withMaster.numSamples == plain.numSamples);
        int n = static_cast<int>(plain.numSamples);
        for (int i = 0; i < n; ++i) {
            REQUIRE(withMaster.buffer.getSample(0, i) == plain.buffer.getSample(0, i));
        }
    }

    SECTION("The monitor path stays out of the render") {
        // The reference track replaces the output buffer when it is active. It
        // is a thing Sowily listens against, never a thing that lands in a file.
        ProjectState monitored = project;
        monitored.referenceTrackActive = true;
        monitored.referenceTrackPath = wavPath;
        monitored.referenceTrackGainDb = 0.0f;
        monitored.metronomeEnabled = true;
        monitored.loopActive = true;
        monitored.loopStart = 0.0;
        monitored.loopEnd = 2.0;

        OfflineRenderResult clean = OfflineRenderService::renderToBuffer(project, params);
        OfflineRenderResult res = OfflineRenderService::renderToBuffer(monitored, params);
        REQUIRE(res.success);

        // Cycle is a monitoring convenience: a render of beats 0-8 is 8 beats
        // long whether or not a 2-beat loop is armed.
        REQUIRE(res.numSamples == clean.numSamples);
    }

    tempDir.deleteRecursively();
}
