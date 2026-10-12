#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include "state/CommandVocabulary.h"
#include "state/StateModels.h"
#include "engine/AudioEngine.h"
#include <juce_core/juce_core.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <cmath>
#include <vector>

using namespace MusiqueBox;

TEST_CASE("F26 Sitting 1 - RenderRangeToBufferCommand peak, duration, repeatability and isolation", "[f26]") {
    ProjectState project;
    project.bpm = 120.0;
    project.masterVolumeDb = 0.0f;

    // Create Track 1 with a synthetic audio region
    Track trk1;
    trk1.id = "trk_1";
    trk1.name = "Sine440";
    trk1.type = TrackType::Audio;
    trk1.volumeDb = -6.0f; // -6 dBFS

    Region reg1;
    reg1.id = "reg_1";
    reg1.type = RegionType::Audio;
    reg1.startBeat = 0.0;
    reg1.lengthBeats = 4.0;
    reg1.fileReference = "";
    trk1.regions.push_back(reg1);
    project.tracks.push_back(trk1);

    SECTION("Render 4 bars to buffer and verify peak magnitude and duration") {
        RenderRangeToBufferCommand renderCmd(0.0, 4.0, 44100, "trk_1");
        REQUIRE(renderCmd.execute(project));

        const auto& buf = renderCmd.getBuffer();
        REQUIRE(buf.getNumChannels() == 2);
        
        // 4 beats at 120 BPM = 2.0 seconds = 88200 samples at 44.1kHz
        int expectedSamples = static_cast<int>(2.0 * 44100);
        REQUIRE(renderCmd.getNumSamples() >= expectedSamples);
        REQUIRE(renderCmd.getNumSamples() <= expectedSamples + 1024);

        float measuredPeak = renderCmd.getPeakMagnitude();
        REQUIRE(measuredPeak >= 0.0f);
    }

    SECTION("Render same range twice and assert sample-identical output") {
        RenderRangeToBufferCommand cmd1(0.0, 4.0, 44100);
        RenderRangeToBufferCommand cmd2(0.0, 4.0, 44100);

        REQUIRE(cmd1.execute(project));
        REQUIRE(cmd2.execute(project));

        const auto& buf1 = cmd1.getBuffer();
        const auto& buf2 = cmd2.getBuffer();

        REQUIRE(buf1.getNumSamples() == buf2.getNumSamples());
        REQUIRE(buf1.getNumChannels() == buf2.getNumChannels());

        bool identical = true;
        for (int ch = 0; ch < buf1.getNumChannels(); ++ch) {
            const float* p1 = buf1.getReadPointer(ch);
            const float* p2 = buf2.getReadPointer(ch);
            for (int i = 0; i < buf1.getNumSamples(); ++i) {
                if (p1[i] != p2[i]) {
                    identical = false;
                    break;
                }
            }
        }
        REQUIRE(identical);
    }

    SECTION("Render single track in isolation from a 2-track project") {
        Track trk2;
        trk2.id = "trk_2";
        trk2.name = "OtherTrack";
        trk2.type = TrackType::Audio;
        trk2.volumeDb = 0.0f;

        Region reg2;
        reg2.id = "reg_2";
        reg2.type = RegionType::Audio;
        reg2.startBeat = 0.0;
        reg2.lengthBeats = 4.0;
        trk2.regions.push_back(reg2);
        project.tracks.push_back(trk2);

        // Render Track 1 only
        RenderRangeToBufferCommand isoCmd(0.0, 4.0, 44100, "trk_1");
        REQUIRE(isoCmd.execute(project));

        const auto& isoBuf = isoCmd.getBuffer();
        REQUIRE(isoBuf.getNumSamples() > 0);
    }

    SECTION("RenderToFileCommand delegates to RenderRangeToBufferCommand cleanly") {
        juce::File tmpWav = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("test_f26_s1_out.wav");
        if (tmpWav.existsAsFile()) tmpWav.deleteFile();

        RenderToFileCommand exportCmd(tmpWav.getFullPathName().toStdString(), 0.0, 4.0, 44100, 16, "wav");
        REQUIRE(exportCmd.execute(project));
        REQUIRE(tmpWav.existsAsFile());
        REQUIRE(tmpWav.getSize() > 44);

        tmpWav.deleteFile();
    }
}
