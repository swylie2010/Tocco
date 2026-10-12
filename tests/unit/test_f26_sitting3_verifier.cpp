#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include "state/CommandVocabulary.h"
#include "state/StateModels.h"
#include "engine/AudioMeasurements.h"
#include <juce_core/juce_core.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <cmath>

using namespace MusiqueBox;

TEST_CASE("F26 Sitting 3 - VerifyRangeCommand and VerifyAssetCommand honesty verifier", "[f26]") {
    ProjectState project;
    project.bpm = 120.0;

    Track trk1; trk1.id = "t_lead"; trk1.name = "Lead"; trk1.type = TrackType::Audio;
    Region r1; r1.id = "r1"; r1.type = RegionType::Audio; r1.startBeat = 0.0; r1.lengthBeats = 4.0;
    trk1.regions.push_back(r1);

    Track trk2; trk2.id = "t_bass"; trk2.name = "Bass"; trk2.type = TrackType::Audio;
    Region r2; r2.id = "r2"; r2.type = RegionType::Audio; r2.startBeat = 0.0; r2.lengthBeats = 4.0;
    trk2.regions.push_back(r2);

    Track trkMuted; trkMuted.id = "t_muted"; trkMuted.name = "MutedSynth"; trkMuted.type = TrackType::Audio; trkMuted.isMuted = true;
    Region rMuted; rMuted.id = "r_m"; rMuted.type = RegionType::Audio; rMuted.startBeat = 0.0; rMuted.lengthBeats = 4.0;
    trkMuted.regions.push_back(rMuted);

    project.tracks.push_back(trk1);
    project.tracks.push_back(trk2);
    project.tracks.push_back(trkMuted);

    SECTION("VerifyRangeCommand catches expected sounding track that is muted and names it") {
        RangeExpectation exp;
        exp.expectedSoundingTracks = { "t_lead", "t_bass", "t_muted" };

        VerifyRangeCommand verifyCmd(0.0, 4.0, exp);
        REQUIRE(verifyCmd.execute(project));

        const auto& res = verifyCmd.getResult();
        REQUIRE_FALSE(res.met);
        REQUIRE(res.expectationsUnmet.size() >= 1);

        bool namedMutedTrack = false;
        for (const auto& unmet : res.expectationsUnmet) {
            if (unmet.find("t_muted") != std::string::npos && unmet.find("measured silent") != std::string::npos) {
                namedMutedTrack = true;
                break;
            }
        }
        REQUIRE(namedMutedTrack);
    }

    SECTION("VerifyAssetCommand fails fixture loop that is a sine wave labelled as drums") {
        juce::File tmpDir = juce::File::getSpecialLocation(juce::File::tempDirectory);
        juce::File fakeDrumFile = tmpDir.getChildFile("fake_sine_drums_loop.wav");
        if (fakeDrumFile.existsAsFile()) fakeDrumFile.deleteFile();

        // Generate a 1-second pure 440 Hz sine wave labelled "drums"
        const int sr = 44100;
        juce::AudioBuffer<float> sineBuf(1, sr);
        for (int i = 0; i < sr; ++i) {
            sineBuf.setSample(0, i, 0.5f * std::sin(2.0 * M_PI * 440.0 * i / sr));
        }

        {
            std::unique_ptr<juce::FileOutputStream> out(fakeDrumFile.createOutputStream());
            juce::WavAudioFormat wav;
            std::unique_ptr<juce::AudioFormatWriter> writer(wav.createWriterFor(out.release(), sr, 1, 16, {}, 0));
            REQUIRE(writer != nullptr);
            writer->writeFromAudioSampleBuffer(sineBuf, 0, sr);
        }

        VerifyAssetCommand assetCmd(fakeDrumFile.getFullPathName().toStdString());
        REQUIRE(assetCmd.execute(project));
        REQUIRE_FALSE(assetCmd.isValid());
        REQUIRE(assetCmd.getContradictionReason().find("contains a pure tone") != std::string::npos);

        fakeDrumFile.deleteFile();
    }

    SECTION("VerifyAssetCommand passes real multi-harmonic audio file") {
        juce::File tmpDir = juce::File::getSpecialLocation(juce::File::tempDirectory);
        juce::File realDrumFile = tmpDir.getChildFile("real_acoustic_drums.wav");
        if (realDrumFile.existsAsFile()) realDrumFile.deleteFile();

        const int sr = 44100;
        juce::AudioBuffer<float> noiseBuf(1, sr);
        juce::Random rng(54321);
        for (int i = 0; i < sr; ++i) {
            noiseBuf.setSample(0, i, 0.4f * (rng.nextFloat() * 2.0f - 1.0f));
        }

        {
            std::unique_ptr<juce::FileOutputStream> out(realDrumFile.createOutputStream());
            juce::WavAudioFormat wav;
            std::unique_ptr<juce::AudioFormatWriter> writer(wav.createWriterFor(out.release(), sr, 1, 16, {}, 0));
            REQUIRE(writer != nullptr);
            writer->writeFromAudioSampleBuffer(noiseBuf, 0, sr);
        }

        VerifyAssetCommand assetCmd(realDrumFile.getFullPathName().toStdString());
        REQUIRE(assetCmd.execute(project));
        REQUIRE(assetCmd.isValid());
        REQUIRE(assetCmd.getContradictionReason().empty());

        realDrumFile.deleteFile();
    }
}
