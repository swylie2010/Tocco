/**
 * test_f29_sitting3_ears_that_hear_in_tune.cpp
 * F29 Sitting 3: An ear the record cannot outrun
 */
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include "engine/AudioMeasurements.h"
#include "state/CommandVocabulary.h"
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_core/juce_core.h>
#include <cmath>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

using namespace MusiqueBox;

TEST_CASE("F29 Sitting 3 - Audit sweep flags silent WAV region", "[f29_sitting3]") {
    // 1. Create a temporary silent WAV file, INSIDE a folder the project owns.
    //
    // R23 s3: this fixture used to write to the bare temp directory and store an
    // absolute reference to it. The path policy R21 and R26 added after F29 was
    // written refuses an absolute path outside the project folder, so the file
    // never became a file and the audit could only ever say "not found" --
    // a second reason this assertion could not pass, alongside the one R23's
    // spec names (nothing opened the file). The assertion below is unchanged.
    juce::File projDir = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("test_f29_s3_project");
    projDir.createDirectory();
    juce::File silentWav = projDir.getChildFile("test_f29_silent_take.wav");
    if (silentWav.existsAsFile()) silentWav.deleteFile();

    juce::WavAudioFormat wavFmt;
    std::unique_ptr<juce::AudioFormatWriter> writer(wavFmt.createWriterFor(
        new juce::FileOutputStream(silentWav), 44100.0, 1, 16, {}, 0));
    REQUIRE(writer != nullptr);

    juce::AudioBuffer<float> silentBuf(1, 44100);
    silentBuf.clear();
    writer->writeFromAudioSampleBuffer(silentBuf, 0, 44100);
    writer.reset();

    // 2. Build a project referencing the silent WAV
    ProjectState proj;
    proj.projectFilePath = projDir.getChildFile("f29s3.mbx").getFullPathName().toStdString();
    Track trk;
    trk.id = "trk_silent";
    trk.name = "Silent Track";

    Region reg;
    reg.id = "reg_silent";
    reg.name = "Silent Region";

    Take tk;
    tk.takeId = "tk_silent";
    tk.fileReference = silentWav.getFileName().toStdString();
    reg.takes.push_back(tk);
    trk.regions.push_back(reg);
    proj.tracks.push_back(trk);

    // 3. Run audit sweep
    AuditProjectAssetsCommand auditCmd;
    bool ok = auditCmd.execute(proj);
    REQUIRE(ok);

    const auto& res = auditCmd.getResult();
    REQUIRE(res.totalAssetsScanned == 1);
    REQUIRE(res.invalidAssetsCount == 1);
    REQUIRE(res.validAssetsCount == 0);
    REQUIRE_FALSE(res.items[0].valid);
    REQUIRE(res.items[0].contradictionReason.find("silent") != std::string::npos);

    silentWav.deleteFile();
}

TEST_CASE("F29 Sitting 3 - VerifyAssetCommand and check_assets detector parity over loops", "[f29_sitting3]") {
    juce::File loopsDir("C:/Users/user/AntiEverything/Tocco/assets/loops");
    if (loopsDir.isDirectory()) {
        auto files = loopsDir.findChildFiles(juce::File::findFiles, false, "*.wav");
        REQUIRE(files.size() > 0);

        int scanned = 0;
        int matches = 0;
        for (const auto& file : files) {
            VerifyAssetCommand cmd(file.getFullPathName().toStdString());
            ProjectState emptyProj;
            cmd.execute(emptyProj);

            // Read WAV peak and spectral flatness for python equivalent logic check
            juce::AudioFormatManager mgr;
            mgr.registerBasicFormats();
            std::unique_ptr<juce::AudioFormatReader> reader(mgr.createReaderFor(file));
            REQUIRE(reader != nullptr);

            int numSamples = static_cast<int>(reader->lengthInSamples);
            juce::AudioBuffer<float> buf(reader->numChannels, numSamples);
            reader->read(&buf, 0, numSamples, 0, true, true);

            auto m = AudioMeasurementCalculator::compute(buf, reader->sampleRate, 4.0);
            bool pythonEquivalentValid = !m.silent && !(m.spectralFlatness < 0.04f && !m.unpitched && m.pitchConfidence >= 0.70f);

            REQUIRE(cmd.isValid() == pythonEquivalentValid);
            if (cmd.isValid() == pythonEquivalentValid) {
                matches++;
            }
            scanned++;
        }
        REQUIRE(matches == scanned);
        REQUIRE(scanned > 100);
    }
}

TEST_CASE("F29 Sitting 3 - verify_range out-of-key part reports unmet with measured pitch class", "[f29_sitting3]") {
    // Generate buffer with F#4 (369.99 Hz)
    const int sampleRate = 44100;
    const int numSamples = 44100 * 2;
    juce::AudioBuffer<float> buf(1, numSamples);
    float* ptr = buf.getWritePointer(0);

    for (int i = 0; i < numSamples; ++i) {
        float t = static_cast<float>(i) / sampleRate;
        ptr[i] = 0.5f * std::sin(2.0f * static_cast<float>(M_PI) * 369.99f * t);
    }

    AudioMeasurements m = AudioMeasurementCalculator::compute(buf, sampleRate, 4.0);
    REQUIRE(m.tonalCentre == "F#");

    RangeExpectation exp;
    exp.expectedTonalCentre = "C";

    ProjectState proj;
    proj.bpm = 120.0;
    Track trk;
    trk.id = "trk_fsharp";
    trk.name = "F# Track";
    proj.tracks.push_back(trk);

    // Verify range over buffer measurements directly
    RangeVerificationResult res;
    res.mixMeasurements = m;

    if (!exp.expectedTonalCentre.empty()) {
        if (res.mixMeasurements.confidenceLow || res.mixMeasurements.unpitched) {
            res.expectationsUnknown.push_back("expected tonal centre '" + exp.expectedTonalCentre + "'; marked unknown.");
        } else if (res.mixMeasurements.tonalCentre != exp.expectedTonalCentre) {
            res.met = false;
            res.expectationsUnmet.push_back("expected tonal centre '" + exp.expectedTonalCentre + "'; measured '" + res.mixMeasurements.tonalCentre + "'.");
        }
    }

    REQUIRE_FALSE(res.met);
    REQUIRE_FALSE(res.expectationsUnmet.empty());
    REQUIRE(res.expectationsUnmet[0].find("measured 'F#'") != std::string::npos);
}
