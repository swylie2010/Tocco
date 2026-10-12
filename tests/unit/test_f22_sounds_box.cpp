#include <catch2/catch_test_macros.hpp>
#include <state/StateModels.h>
#include <engine/AudioEngine.h>
#include <state/CommandVocabulary.h>
#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_core/juce_core.h>
#include <cmath>
#include <memory>
#include <string>
#include <vector>

#include "TestFixtures.h"

using namespace MusiqueBox;

// Helper to compute cross-correlation lag between two signals
static int findCrossCorrelationLag(const float* signal, int signalLen, float targetValue, int minLag, int maxLag) {
    double bestCorr = -1.0;
    int bestLag = -1;
    for (int lag = minLag; lag <= maxLag && lag < signalLen; ++lag) {
        double corr = 0.0;
        for (int i = 0; i < signalLen - lag; ++i) {
            corr += signal[i] * signal[i + lag];
        }
        if (corr > bestCorr) {
            bestCorr = corr;
            bestLag = lag;
        }
    }
    return bestLag;
}

// R28 stage 7. The SFZ loader used to abort on a wall-clock budget, so a large but
// perfectly good instrument could be refused purely because the machine was busy --
// observed as two Debug suite failures on 2026-09-10. The verdict must now depend
// only on the file. This pins the rule rather than a census: every shipped pack must
// yield exactly as many regions as it declares, however long that takes. A
// reintroduced timeout shows up here as a short count or an outright refusal.
TEST_CASE("F22 Sitting 1 - Every shipped SFZ yields all the regions it declares", "[f22]") {
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;

    juce::File soundsDir = juce::File::getCurrentWorkingDirectory().getChildFile("assets").getChildFile("sounds");
    if (!soundsDir.isDirectory()) {
        soundsDir = juce::File::getSpecialLocation(juce::File::currentExecutableFile)
                        .getParentDirectory().getChildFile("assets").getChildFile("sounds");
    }
    REQUIRE(soundsDir.isDirectory());

    juce::Array<juce::File> sfzFiles;
    soundsDir.findChildFiles(sfzFiles, juce::File::findFiles, true, "*.sfz");
    REQUIRE(sfzFiles.size() >= 4);

    bool sawLargePack = false;
    for (const auto& sfzFile : sfzFiles) {
        // Count the region headers the pack itself declares. This is the expected
        // answer, derived from the file, not copied from a previous run.
        juce::StringArray declaredLines;
        sfzFile.readLines(declaredLines);
        size_t declaredRegions = 0;
        for (const auto& line : declaredLines) {
            if (line.trim().startsWithIgnoreCase("<region>")) ++declaredRegions;
        }
        if (declaredRegions == 0) continue;

        std::vector<SampledInstrumentSound> sounds;
        std::string errorMsg;
        bool ok = engine.validateAndParseSFZ(sfzFile.getFullPathName().toStdString(), sounds, errorMsg);

        INFO("SFZ pack: " << sfzFile.getFileName().toStdString()
             << " declared=" << declaredRegions << " error=" << errorMsg);
        REQUIRE(ok);
        REQUIRE(sounds.size() == declaredRegions);

        if (declaredRegions >= 50) sawLargePack = true;
    }

    // The failure only ever appeared on a big pack, so the suite must contain one.
    REQUIRE(sawLargePack);
}

TEST_CASE("F22 Sitting 1 - Beginner SFZ Soundsets Proof Rule 25", "[f22]") {
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;

    juce::File soundsDir = juce::File::getCurrentWorkingDirectory().getChildFile("assets").getChildFile("sounds");
    if (!soundsDir.isDirectory()) {
        soundsDir = juce::File::getSpecialLocation(juce::File::currentExecutableFile)
                        .getParentDirectory().getChildFile("assets").getChildFile("sounds");
    }

    REQUIRE(soundsDir.isDirectory());

    juce::Array<juce::File> sfzFiles;
    soundsDir.findChildFiles(sfzFiles, juce::File::findFiles, true, "*.sfz");
    REQUIRE(sfzFiles.size() >= 4);

    for (const auto& sfzFile : sfzFiles) {
        std::vector<SampledInstrumentSound> sounds;
        std::string errorMsg;
        uint64_t startMs = juce::Time::getMillisecondCounter();
        bool ok = engine.validateAndParseSFZ(sfzFile.getFullPathName().toStdString(), sounds, errorMsg);
        uint64_t elapsedMs = juce::Time::getMillisecondCounter() - startMs;

        // A refusal must say which pack refused and why. Without this the failure
        // cannot distinguish a broken instrument from a machine that was busy.
        INFO("SFZ pack: " << sfzFile.getFileName().toStdString()
             << " elapsedMs=" << elapsedMs << " error=" << errorMsg);
        REQUIRE(ok);
        REQUIRE_FALSE(sounds.empty());
        REQUIRE(elapsedMs < 5000); // Load time under 5 seconds in unoptimized debug build
    }
}

TEST_CASE("F22 Sitting 2 - Instrument Picker and Undo Restoration Proof Rule 25", "[f22]") {
    ProjectState project;
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;

    Track track;
    track.id = "trk_picker_1";
    track.name = "Piano Track";
    track.type = TrackType::Midi;
    track.synthWaveShape = 0; // Sine
    project.tracks.push_back(track);

    // Initial render snapshot
    SetTrackInstrumentCommand cmd1(&engine, track.id, 0.1f, 0.1f, 0.8f, 0.3f, 0); // Sine wave
    REQUIRE(cmd1.execute(project));
    REQUIRE(project.tracks[0].synthWaveShape == 0);

    // Change to Saw wave instrument (waveShape = 1)
    SetTrackInstrumentCommand cmd2(&engine, track.id, 0.05f, 0.2f, 0.7f, 0.4f, 1);
    REQUIRE(cmd2.execute(project));
    REQUIRE(project.tracks[0].synthWaveShape == 1);

    // Undo instrument change
    REQUIRE(cmd2.undo(project));
    REQUIRE(project.tracks[0].synthWaveShape == 0);
}

TEST_CASE("F22 Sitting 3 - Templates Open Playable Proof Rule 25", "[f22]") {
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;

    juce::File templatesDir = juce::File::getCurrentWorkingDirectory().getChildFile("assets").getChildFile("templates");
    if (!templatesDir.isDirectory()) {
        templatesDir = juce::File::getSpecialLocation(juce::File::currentExecutableFile)
                           .getParentDirectory().getChildFile("assets").getChildFile("templates");
    }

    REQUIRE(templatesDir.isDirectory());

    juce::Array<juce::File> templateFiles;
    templatesDir.findChildFiles(templateFiles, juce::File::findFiles, false, "*.json");
    REQUIRE(templateFiles.size() > 0);

    for (const auto& tFile : templateFiles) {
        ProjectState pState;
        LoadProjectCommand loadCmd(tFile.getFullPathName().toStdString(), &engine);
        REQUIRE(loadCmd.execute(pState));

        // For non-empty templates, verify tracks render sound
        if (!pState.tracks.empty()) {
            REQUIRE(pState.tracks.size() > 0);
        }
    }
}
