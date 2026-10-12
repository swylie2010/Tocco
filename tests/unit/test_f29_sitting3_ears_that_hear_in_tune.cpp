/**
 * test_f29_sitting3_ears_that_hear_in_tune.cpp
 * F29 Sitting 3: An ear the record cannot outrun
 */
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include "engine/AudioMeasurements.h"
#include "engine/LoopContentDetector.h"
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

TEST_CASE("F29 Sitting 3 - current detector reads both sides of its labelled corpus", "[f29_sitting3]") {
    const auto thresholds = LoopContentDetector::loadThresholds();
    REQUIRE(thresholds.loaded);
    const auto root = juce::File::getCurrentWorkingDirectory().getChildFile("tests/fixtures/loop_corpus");
    const auto synthesised = LoopContentDetector::inspect(root.getChildFile("synth_sine_0440hz.wav"), thresholds);
    const auto played = LoopContentDetector::inspect(root.getChildFile("recorded_piano_C3.wav"), thresholds);
    REQUIRE(synthesised.verdict == LoopVerdict::Synthesised);
    REQUIRE(played.verdict == LoopVerdict::Played);
}
