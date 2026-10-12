#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <engine/OfflineRenderService.h>
#include <state/StateModels.h>
#include <state/UndoStack.h>
#include <ui/ControlHarness.h>
#include <ui/MainComponent.h>

#include "TestFixtures.h"

using namespace MusiqueBox;
using Catch::Approx;

namespace {
juce::File writeSineFixture(float amplitude = 0.4f, const juce::String& name = "headroom.wav")
{
    const auto dir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                         .getChildFile("tocco_f44_harness");
    dir.createDirectory();
    const auto file = dir.getChildFile(name);
    if (file.existsAsFile()) file.deleteFile();
    auto stream = std::make_unique<juce::FileOutputStream>(file);
    juce::WavAudioFormat format;
    auto writer = std::unique_ptr<juce::AudioFormatWriter>(
        format.createWriterFor(stream.release(), 44100, 1, 24, {}, 0));
    juce::AudioBuffer<float> audio(1, 88200);
    for (int i = 0; i < audio.getNumSamples(); ++i)
        audio.setSample(0, i, amplitude
            * static_cast<float>(std::sin(juce::MathConstants<double>::twoPi * 440.0 * i / 44100.0)));
    writer->writeFromAudioSampleBuffer(audio, 0, audio.getNumSamples());
    return file;
}

ProjectState audibleProject(const juce::File& audioFile)
{
    ProjectState project;
    project.bpm = 120.0;
    project.projectFilePath = audioFile.getSiblingFile("f44_fixture.tocco").getFullPathName().toStdString();
    Track track;
    track.id = "trk_f44_audio";
    track.name = "F44 Sine";
    track.type = TrackType::Audio;
    Region region;
    region.id = "rgn_f44_audio";
    region.type = RegionType::Audio;
    region.startBeat = 0.0;
    region.lengthBeats = 4.0;
    region.fileReference = audioFile.getFullPathName().toStdString();
    track.regions.push_back(region);
    project.tracks.push_back(track);
    return project;
}
}

TEST_CASE("F44 s2 hears a six decibel master-fader change", "[f44][harness][audio]")
{
    const auto audioFile = writeSineFixture();
    auto project = audibleProject(audioFile);
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    UndoStack undoStack(10);
    auto mainOwner = TestFixtures::makeMainComponent(
        project, engine, undoStack, {.detachAudioCallback = true, .width = 1280, .height = 720});
    mainOwner->pressControlByName("mixer_toggle_btn", [&] { return mainOwner->mixerPanelVisibleForTest(); });

    const auto result = ControlHarness::measureActMeasure(
        project, {0.0, 4.0, 44100},
        [&] { return mainOwner->dragSliderToValueByName(
            "master_gain", -6.0, [&] { return project.masterVolumeDb == Approx(-6.0).margin(0.11); }); },
        ControlAudibleExpectation::peakDeltaDb(-6.0f, 0.25f));

    REQUIRE(result.interaction.status == ControlPressStatus::passed);
    INFO("failure=" << result.failure << ", before=" << result.before.peakDbFS
         << ", after=" << result.after.peakDbFS << ", project gain=" << project.masterVolumeDb);
    REQUIRE(result.passed);
    REQUIRE(result.after.peakDbFS - result.before.peakDbFS == Approx(-6.0f).margin(0.25f));
}

TEST_CASE("F44 s2 hears a named track mute as silence", "[f44][harness][audio]")
{
    const auto audioFile = writeSineFixture();
    auto project = audibleProject(audioFile);
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    UndoStack undoStack(10);
    auto mainOwner = TestFixtures::makeMainComponent(
        project, engine, undoStack, {.detachAudioCallback = true, .width = 1280, .height = 720});

    const auto result = ControlHarness::measureActMeasure(
        project, {0.0, 4.0, 44100, "trk_f44_audio"},
        [&] { return mainOwner->pressControlByName(
            "track.trk_f44_audio.mute", [&] { return project.tracks[0].isMuted; }); },
        ControlAudibleExpectation::silent());

    REQUIRE(result.passed);
    REQUIRE_FALSE(result.before.silent);
    REQUIRE(result.after.silent);
}

// 2026-09-28: this case used to REQUIRE the master's -6 dB to measure wrong on a
// full-scale file, because a hidden 1.5x region gain pushed it into the output
// clipper (the "limiter boundary"). Both are gone -- playback is the file -- so a
// full-scale file now follows the master exactly, which is what a person expects.
TEST_CASE("F44 s2 hot material at full scale follows the master gain exactly", "[f44][harness][audio]")
{
    const auto audioFile = writeSineFixture(1.0f, "hot_signal.wav");
    auto project = audibleProject(audioFile);
    auto engineOwner = TestFixtures::makeEngine();
    UndoStack undoStack(10);
    auto mainOwner = TestFixtures::makeMainComponent(
        project, *engineOwner, undoStack, {.detachAudioCallback = true, .width = 1280, .height = 720});
    mainOwner->pressControlByName("mixer_toggle_btn", [&] { return mainOwner->mixerPanelVisibleForTest(); });

    const auto result = ControlHarness::measureActMeasure(
        project, {0.0, 4.0, 44100},
        [&] { return mainOwner->dragSliderToValueByName(
            "master_gain", -6.0, [&] { return project.masterVolumeDb == Approx(-6.0).margin(0.11); }); },
        ControlAudibleExpectation::peakDeltaDb(-6.0f, 0.25f));

    REQUIRE(result.interaction.status == ControlPressStatus::passed);
    INFO(result.failure);
    REQUIRE(result.passed);
    REQUIRE(std::abs((result.after.peakDbFS - result.before.peakDbFS) + 6.0f) <= 0.25f);
}

TEST_CASE("F44 s2 rejects a disconnected gain and a meaningless tolerance", "[f44][harness][audio]")
{
    const auto audioFile = writeSineFixture();
    auto project = audibleProject(audioFile);
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    UndoStack undoStack(10);
    auto mainOwner = TestFixtures::makeMainComponent(
        project, engine, undoStack, {.detachAudioCallback = true, .width = 1280, .height = 720});
    mainOwner->pressControlByName("mixer_toggle_btn", [&] { return mainOwner->mixerPanelVisibleForTest(); });
    mainOwner->getMasterVolumeSliderForTest().removeListener(mainOwner.get());

    const auto disconnected = ControlHarness::measureActMeasure(
        project, {0.0, 4.0, 44100},
        [&] { return mainOwner->dragSliderToValueByName(
            "master_gain", -6.0, [&] { return project.masterVolumeDb == -6.0f; }); },
        ControlAudibleExpectation::peakDeltaDb(-6.0f, 0.25f));
    REQUIRE_FALSE(disconnected.passed);
    REQUIRE(disconnected.failure.find("state changed, sound did not") != std::string::npos);

    std::string validationError;
    REQUIRE_FALSE(ControlAudibleExpectation::peakDeltaDb(-6.0f, 40.0f).isValid(validationError));
    REQUIRE(validationError.find("40") != std::string::npos);
}

TEST_CASE("F44 runs the first ten controls and restores the fixture state", "[f44][harness][audio]")
{
    const auto audioFile = writeSineFixture();
    auto project = audibleProject(audioFile);
    auto engineOwner = TestFixtures::makeEngine();
    UndoStack undoStack(40);
    auto mainOwner = TestFixtures::makeMainComponent(
        project, *engineOwner, undoStack, {.detachAudioCallback = true, .width = 1280, .height = 720});

    const auto report = mainOwner->runControlHarness();
    INFO(report.plainText());
    REQUIRE(report.entries.size() == 10);
    REQUIRE(report.audibleExercised == 4);
    REQUIRE(report.nonAudioExercised == 6);
    REQUIRE(report.passed());
    REQUIRE(project.masterVolumeDb == Approx(0.0f).margin(0.11));
    REQUIRE(project.tracks.front().volumeDb == Approx(0.0f).margin(0.11));
    REQUIRE_FALSE(project.tracks.front().isMuted);
    REQUIRE(project.bpm == Approx(120.0).margin(0.11));
}
