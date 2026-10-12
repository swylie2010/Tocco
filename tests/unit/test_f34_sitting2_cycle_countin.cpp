#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>
#include <state/StateModels.h>
#include <state/CommandVocabulary.h>
#include <engine/AudioEngine.h>
#include <shadow/ShadowState.h>
#include <juce_audio_formats/juce_audio_formats.h>

#include "TestFixtures.h"

using namespace MusiqueBox;
using Catch::Approx;

TEST_CASE("F34 Sitting 2 - Count-In, Cycle Punch, and Singer's Loop", "[f34][punch][sitting2]") {
    ProjectState project;
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    UndoStack stack;

    juce::File tempDir = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("ToccoTest_F34_Sitting2");
    if (tempDir.exists()) tempDir.deleteRecursively();
    tempDir.createDirectory();

    juce::File projFile = tempDir.getChildFile("test_cycle.tocco");
    project.projectFilePath = projFile.getFullPathName().toStdString();

    juce::File recDir = tempDir.getChildFile("recorded_audio");
    recDir.createDirectory();

    Track track;
    track.id = "trk_vocal2";
    track.name = "Lead Vocal Loop";
    track.type = TrackType::Audio;
    track.isArmed = true;
    project.tracks.push_back(track);

    REQUIRE(syncEngineTracks(project, engine));
    engine.prepareToPlay(44100.0, 512);

    SECTION("1. Count-In duration verification") {
        REQUIRE(stack.executeCommand(std::make_unique<SetCountInBarsCommand>(engine, 2), project));
        REQUIRE(project.countInBars == 2);
        project.countInEnabled = true;

        // In 4/4 time signature, 2 bars count-in = 8 beat clicks
        int expectedClicks = project.countInBars * project.timeSignatureNumerator;
        REQUIRE(expectedClicks == 8);

        // Pre-roll playhead calculation: start at beat 0, count-in moves playhead back 8 beats
        double playheadBefore = 4.0;
        engine.setPlayheadBeats(playheadBefore);
        REQUIRE(stack.executeCommand(std::make_unique<ToggleRecordingCommand>(engine), project));
        
        // Assert playhead was offset backward by count-in beats (4.0 - 8.0 = -4.0)
        double countInBeats = 2 * 4.0;
        REQUIRE(engine.getPlayheadBeats() == Approx(playheadBefore - countInBeats));

        std::vector<AudioEngine::RecordedAudioFile> unusedRecFiles;
        engine.stopAudioRecording(unusedRecFiles);
    }

    SECTION("2. Cycle-record with punch: multiple passes land as distinct takes") {
        stack.executeCommand(std::make_unique<SetPunchBoundsCommand>(engine, 2.0, 6.0), project);
        stack.executeCommand(std::make_unique<TogglePunchCommand>(engine, true), project);
        project.loopActive = true;
        project.loopStart = 2.0;
        project.loopEnd = 6.0;

        engine.setPlayheadBeats(2.0);
        REQUIRE(stack.executeCommand(std::make_unique<ToggleRecordingCommand>(engine), project));

        // Create 3 cycle passes across punch range
        std::vector<AudioEngine::RecordedAudioFile> recFiles;
        std::string pass1Path = recDir.getChildFile("pass1.wav").getFullPathName().toStdString();
        std::string pass2Path = recDir.getChildFile("pass2.wav").getFullPathName().toStdString();
        std::string pass3Path = recDir.getChildFile("pass3.wav").getFullPathName().toStdString();

        // Create dummy pass WAV files
        for (const auto& path : { pass1Path, pass2Path, pass3Path }) {
            juce::File f(path);
            auto stream = std::make_unique<juce::FileOutputStream>(f);
            juce::WavAudioFormat wav;
            auto w = wav.createWriterFor(stream.release(), 44100.0, 1, 16, {}, 0);
            juce::AudioBuffer<float> b(1, 88200); // 2 seconds = 4 beats at 120 BPM
            b.clear();
            w->writeFromAudioSampleBuffer(b, 0, 88200);
            delete w;
        }

        recFiles.push_back({ "trk_vocal2", pass1Path, 2.0, 2.0, 0 });
        recFiles.push_back({ "trk_vocal2", pass2Path, 2.0, 2.0, 1 });
        recFiles.push_back({ "trk_vocal2", pass3Path, 2.0, 2.0, 2 });

        REQUIRE(stack.executeCommand(std::make_unique<CommitRecordingCommand>(std::vector<RecordedMidiNote>{}, recFiles, &engine), project));

        Track* trk = findTrack(project, "trk_vocal2");
        REQUIRE(trk != nullptr);
        REQUIRE(!trk->regions.empty());

        Region& rgn = trk->regions[0];
        // Assert exactly three takes exist on that region, each containing punched audio
        REQUIRE(rgn.takes.size() == 3);
        // R22 s1 rule 2: what a take STORES is relative to the project folder.
        // The property under test -- three passes landing as three distinct takes
        // holding the three files that were recorded -- is asserted by resolving
        // each stored reference back to the file it names.
        REQUIRE(resolveAssetPath(rgn.takes[0].fileReference, project) == juce::File(juce::String(pass1Path)));
        REQUIRE(resolveAssetPath(rgn.takes[1].fileReference, project) == juce::File(juce::String(pass2Path)));
        REQUIRE(resolveAssetPath(rgn.takes[2].fileReference, project) == juce::File(juce::String(pass3Path)));
        for (const auto& tk : rgn.takes) {
            REQUIRE_FALSE(juce::File::isAbsolutePath(juce::String(tk.fileReference)));
        }
        REQUIRE(rgn.activeTakeId == rgn.takes[2].takeId);
    }

    tempDir.deleteRecursively();
}
