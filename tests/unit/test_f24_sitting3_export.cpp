#include <catch2/catch_test_macros.hpp>
#include <state/StateModels.h>
#include <engine/AudioEngine.h>
#include <state/CommandVocabulary.h>
#include <juce_core/juce_core.h>
#include <memory>
#include <string>
#include <atomic>

using namespace MusiqueBox;

TEST_CASE("F24 Sitting 3 — Export Progress, Cancel & Cleanup Proof", "[f24]") {
    ProjectState project;
    project.bpm = 120.0;
    project.projectFilePath = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("Summer Breeze Demo.musique").getFullPathName().toStdString();

    Track track;
    track.id = "trk_export_1";
    track.name = "Export Audio Track";
    track.type = TrackType::Audio;

    juce::File tempWavFile = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("test_f24_s3_source.wav");
    if (tempWavFile.existsAsFile()) tempWavFile.deleteFile();

    {
        juce::WavAudioFormat wavFormat;
        std::unique_ptr<juce::FileOutputStream> out(tempWavFile.createOutputStream());
        REQUIRE(out != nullptr);
        std::unique_ptr<juce::AudioFormatWriter> writer(wavFormat.createWriterFor(out.release(), 44100.0, 2, 16, {}, 0));
        REQUIRE(writer != nullptr);
        juce::AudioBuffer<float> buf(2, 44100 * 2);
        buf.clear();
        writer->writeFromAudioSampleBuffer(buf, 0, buf.getNumSamples());
    }

    Region region;
    region.id = "rgn_export_1";
    region.type = RegionType::Audio;
    region.name = "Test Audio";
    region.startBeat = 0.0;
    region.lengthBeats = 4.0;
    region.fileReference = tempWavFile.getFullPathName().toStdString();
    track.regions.push_back(region);
    project.tracks.push_back(track);

    SECTION("Cancel export mid-render cleans up partial file completely") {
        juce::File cancelExportFile = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("test_f24_cancel_export.wav");
        if (cancelExportFile.existsAsFile()) cancelExportFile.deleteFile();

        std::atomic<int> blockCount{0};
        auto isCancelled = [&blockCount]() -> bool {
            blockCount++;
            return blockCount > 2; // Cancel after 2 blocks
        };

        float lastProgress = 0.0f;
        auto onProgress = [&lastProgress](float p) {
            lastProgress = p;
        };

        RenderToFileCommand cmd(cancelExportFile.getFullPathName().toStdString(), 0.0, 8.0, 44100, 16, "wav", 256, isCancelled, onProgress);
        bool ok = cmd.execute(project);

        REQUIRE_FALSE(ok);
        REQUIRE_FALSE(cancelExportFile.existsAsFile());
        REQUIRE(cmd.getErrorMessage().find("cancelled") != std::string::npos);

        if (tempWavFile.existsAsFile()) tempWavFile.deleteFile();
    }

    SECTION("Progress callback tracks render; an MP3 rate the encoder lacks is refused, not changed") {
        juce::File mp3ExportFile = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("test_f24_progress_export.mp3");
        if (mp3ExportFile.existsAsFile()) mp3ExportFile.deleteFile();

        float maxProgressSeen = 0.0f;
        auto onProgress = [&maxProgressSeen](float p) {
            if (p > maxProgressSeen) maxProgressSeen = p;
        };

        // F72: 96000 Hz MP3 is refused by name (it used to be written at 44100 and called done).
        RenderToFileCommand refused(mp3ExportFile.getFullPathName().toStdString(), 0.0, 4.0, 96000, 16, "mp3", 256, nullptr, onProgress);
        REQUIRE_FALSE(refused.execute(project));
        REQUIRE(refused.getErrorMessage().find("mp3 export does not offer 96000 Hz") != std::string::npos);
        REQUIRE_FALSE(mp3ExportFile.existsAsFile());

        RenderToFileCommand cmd(mp3ExportFile.getFullPathName().toStdString(), 0.0, 4.0, 48000, 16, "mp3", 256, nullptr, onProgress);
        bool ok = cmd.execute(project);

        REQUIRE(ok);
        REQUIRE(mp3ExportFile.existsAsFile());
        REQUIRE(mp3ExportFile.getSize() > 0);
        REQUIRE(maxProgressSeen >= 0.99f);

        mp3ExportFile.deleteFile();
        if (tempWavFile.existsAsFile()) tempWavFile.deleteFile();
    }
}
