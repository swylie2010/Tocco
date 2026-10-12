#include <catch2/catch_test_macros.hpp>
#include <state/StateModels.h>
#include <engine/AudioEngine.h>
#include <state/CommandVocabulary.h>
#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <cmath>
#include <memory>
#include <string>

using namespace MusiqueBox;

TEST_CASE("F20c Sitting 2 - MP3 Export and Decoder Proof Rule 25", "[f20c]") {
    ProjectState project;
    project.bpm = 120.0;
    project.keyRoot = "C";
    project.keyScale = "major";

    // Add audio track with a synthetic audio region (4 beats = 2.0s duration at 120 BPM)
    Track track;
    track.id = "track_1";
    track.name = "Test Audio Track";
    track.type = TrackType::Audio;

    double sampleRate = 44100.0;
    double durationBeats = 4.0;
    double sourceDurationSec = (60.0 / project.bpm) * durationBeats; // 2.0 seconds
    int totalSamples = static_cast<int>(sourceDurationSec * sampleRate);

    juce::File tempWavFile = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("test_f20c_source.wav");
    if (tempWavFile.existsAsFile()) tempWavFile.deleteFile();

    {
        juce::WavAudioFormat wavFormat;
        std::unique_ptr<juce::FileOutputStream> out(tempWavFile.createOutputStream());
        REQUIRE(out != nullptr);
        std::unique_ptr<juce::AudioFormatWriter> writer(wavFormat.createWriterFor(out.release(), sampleRate, 2, 16, {}, 0));
        REQUIRE(writer != nullptr);

        juce::AudioBuffer<float> sourceBuf(2, totalSamples);
        float* ch0 = sourceBuf.getWritePointer(0);
        float* ch1 = sourceBuf.getWritePointer(1);
        for (int i = 0; i < totalSamples; ++i) {
            float sample = static_cast<float>(0.5 * std::sin(2.0 * juce::MathConstants<double>::pi * 440.0 * (i / sampleRate)));
            ch0[i] = sample;
            ch1[i] = sample;
        }
        writer->writeFromAudioSampleBuffer(sourceBuf, 0, totalSamples);
    }

    Region region;
    region.id = "region_1";
    region.type = RegionType::Audio;
    region.name = "Test Region";
    region.startBeat = 0.0;
    region.lengthBeats = durationBeats;
    region.fileReference = tempWavFile.getFullPathName().toStdString();
    track.regions.push_back(region);
    project.tracks.push_back(track);

    juce::File mp3ExportFile = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("test_f20c_export_256k.mp3");
    if (mp3ExportFile.existsAsFile()) mp3ExportFile.deleteFile();

    juce::File wavExportFile = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("test_f20c_export.wav");
    if (wavExportFile.existsAsFile()) wavExportFile.deleteFile();

    // Export WAV
    RenderToFileCommand wavCmd(wavExportFile.getFullPathName().toStdString(), 0.0, durationBeats, 44100, 16, "wav", 0);
    REQUIRE(wavCmd.execute(project));
    REQUIRE(wavExportFile.existsAsFile());

    // Export MP3 @ 256 kbps
    RenderToFileCommand mp3Cmd(mp3ExportFile.getFullPathName().toStdString(), 0.0, durationBeats, 44100, 16, "mp3", 256);
    REQUIRE(mp3Cmd.execute(project));
    REQUIRE(mp3ExportFile.existsAsFile());
    REQUIRE(mp3ExportFile.getSize() > 0);

    // Read WAV export duration & peak
    juce::AudioFormatManager formatManager;
    formatManager.registerBasicFormats();
#if JUCE_WINDOWS
    formatManager.registerFormat(new juce::WindowsMediaAudioFormat(), true);
#endif

    std::unique_ptr<juce::AudioFormatReader> wavReader(formatManager.createReaderFor(wavExportFile));
    REQUIRE(wavReader != nullptr);
    double wavDurationSec = static_cast<double>(wavReader->lengthInSamples) / wavReader->sampleRate;
    REQUIRE(std::abs(wavDurationSec - sourceDurationSec) < 0.01);

    juce::AudioBuffer<float> wavBuf(static_cast<int>(wavReader->numChannels), static_cast<int>(wavReader->lengthInSamples));
    wavReader->read(&wavBuf, 0, static_cast<int>(wavReader->lengthInSamples), 0, true, true);
    float wavPeak = wavBuf.getMagnitude(0, wavBuf.getNumSamples());

    // Read MP3 export duration & peak (must be non-null and valid)
    std::unique_ptr<juce::AudioFormatReader> mp3Reader(formatManager.createReaderFor(mp3ExportFile));
    REQUIRE(mp3Reader != nullptr);
    double mp3DurationSec = static_cast<double>(mp3Reader->lengthInSamples) / mp3Reader->sampleRate;
    // MP3 frame duration is 1152 samples (~26ms). Assert duration within 1 frame (0.06s tolerance)
    REQUIRE(std::abs(mp3DurationSec - sourceDurationSec) < 0.06);

    juce::AudioBuffer<float> mp3Buf(static_cast<int>(mp3Reader->numChannels), static_cast<int>(mp3Reader->lengthInSamples));
    mp3Reader->read(&mp3Buf, 0, static_cast<int>(mp3Reader->lengthInSamples), 0, true, true);
    float mp3Peak = mp3Buf.getMagnitude(0, mp3Buf.getNumSamples());

    // Assert peak matches WAV within encoder tolerance
    REQUIRE(std::abs(mp3Peak - wavPeak) < 0.15f);

    // Clean temp test files
    tempWavFile.deleteFile();
    mp3ExportFile.deleteFile();
    wavExportFile.deleteFile();
}
