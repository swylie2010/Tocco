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

TEST_CASE("F34 Sitting 1 - Audio Punch Sample-Accurate Path & Equal-Power Crossfade", "[f34][punch][sitting1]") {
    ProjectState project;
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    UndoStack stack;

    juce::File tempDir = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("ToccoTest_F34_Sitting1");
    if (tempDir.exists()) tempDir.deleteRecursively();
    tempDir.createDirectory();
    
    juce::File projFile = tempDir.getChildFile("test_punch.tocco");
    project.projectFilePath = projFile.getFullPathName().toStdString();
    
    juce::File recDir = tempDir.getChildFile("recorded_audio");
    recDir.createDirectory();

    // Create an audio track with an existing continuous take (beats 0.0 to 12.0)
    Track track;
    track.id = "trk_vocal";
    track.name = "Lead Vocal";
    track.type = TrackType::Audio;
    track.isArmed = true;

    std::string origWavPath = recDir.getChildFile("vocal_take1.wav").getFullPathName().toStdString();
    {
        juce::File origFile(origWavPath);
        auto fileStream = std::make_unique<juce::FileOutputStream>(origFile);
        juce::WavAudioFormat wavFormat;
        auto writer = wavFormat.createWriterFor(fileStream.release(), 44100.0, 1, 16, {}, 0);
        REQUIRE(writer != nullptr);
        
        // 12 beats at 120 BPM = 6.0 seconds = 264,600 samples of 440 Hz tone
        int numSamples = 264600;
        juce::AudioBuffer<float> buf(1, numSamples);
        for (int s = 0; s < numSamples; ++s) {
            buf.setSample(0, s, 0.5f * std::sin(2.0f * juce::MathConstants<float>::pi * 440.0f * s / 44100.0f));
        }
        writer->writeFromAudioSampleBuffer(buf, 0, numSamples);
        delete writer;
    }

    Region origRegion;
    origRegion.id = "rgn_vocal_1";
    origRegion.type = RegionType::Audio;
    origRegion.name = "Original Vocal Verse";
    origRegion.startBeat = 0.0;
    origRegion.lengthBeats = 12.0;
    origRegion.fileReference = origWavPath;
    
    Take origTake;
    origTake.takeId = "rgn_vocal_1_take_1";
    origTake.label = "Original Take 1";
    origTake.source = TakeSource::Recorded;
    origTake.fileReference = origWavPath;
    origRegion.takes.push_back(origTake);
    origRegion.activeTakeId = origTake.takeId;

    track.regions.push_back(origRegion);
    project.tracks.push_back(track);

    REQUIRE(syncEngineTracks(project, engine));
    engine.prepareToPlay(44100.0, 512);

    SECTION("1. Set punch bounds, pre-roll, post-roll, and toggle punch") {
        REQUIRE(stack.executeCommand(std::make_unique<SetPunchBoundsCommand>(engine, 4.0, 8.0), project));
        REQUIRE(project.punchInBeat == Approx(4.0));
        REQUIRE(project.punchOutBeat == Approx(8.0));

        REQUIRE(stack.executeCommand(std::make_unique<SetPrePostRollCommand>(engine, 1.0, 1.0), project));
        REQUIRE(project.preRollBeats == Approx(1.0));
        REQUIRE(project.postRollBeats == Approx(1.0));

        REQUIRE(stack.executeCommand(std::make_unique<TogglePunchCommand>(engine, true), project));
        REQUIRE(project.punchEnabled == true);
    }

    SECTION("2. Execute punch recording and verify sample-accurate punch file") {
        stack.executeCommand(std::make_unique<SetPunchBoundsCommand>(engine, 4.0, 8.0), project);
        stack.executeCommand(std::make_unique<SetPrePostRollCommand>(engine, 1.0, 1.0), project);
        stack.executeCommand(std::make_unique<TogglePunchCommand>(engine, true), project);

        // Pre-roll starts at beat 3.0 (4.0 - 1.0 pre-roll)
        engine.setPlayheadBeats(3.0);
        REQUIRE(stack.executeCommand(std::make_unique<ToggleRecordingCommand>(engine), project));
        REQUIRE(engine.isRecording() == true);
        REQUIRE(engine.isPunchEnabled() == true);

        // Process audio blocks covering beats 3.0 to 9.0 (pre-roll, punch window, post-roll)
        juce::AudioBuffer<float> inputBuf(1, 512);
        juce::AudioBuffer<float> outputBuf(2, 512);
        juce::MidiBuffer dummyMidi;

        for (int s = 0; s < 512; ++s) {
            inputBuf.setSample(0, s, 0.8f * std::sin(2.0f * juce::MathConstants<float>::pi * 880.0f * s / 44100.0f));
        }

        // Simulate 6 seconds of recording at 120 BPM (beats 3.0 to 15.0)
        int blocks = static_cast<int>(6.0 * 44100.0 / 512.0);
        for (int b = 0; b < blocks; ++b) {
            engine.processBlock(inputBuf, outputBuf, dummyMidi);
            // F34c s1: the record FIFO holds 32,768 samples and drops what it
            // cannot take. A tight loop fills it in 64 blocks, so before this
            // yield the punched file was 0.74 s of the 2.0 s it asks for below --
            // the harness outrunning the writer thread, not the recorder failing.
            // The assertion is untouched.
            if (b % 4 == 3) juce::Thread::sleep(1);
        }

        std::vector<AudioEngine::RecordedAudioFile> recFiles;
        engine.stopAudioRecording(recFiles);
        REQUIRE(!recFiles.empty());
        REQUIRE(recFiles[0].trackId == "trk_vocal");
        
        // Assert punch file startBeat is set to punchInBeat (4.0)
        REQUIRE(recFiles[0].startBeat == Approx(4.0));
        
        // Assert recorded punch duration matches punch range (4.0 beats = 2.0 seconds at 120 BPM)
        REQUIRE(recFiles[0].durationSeconds == Approx(2.0).margin(0.1));

        // Commit recording into project and verify take creation and crossfades
        REQUIRE(stack.executeCommand(std::make_unique<CommitRecordingCommand>(std::vector<RecordedMidiNote>{}, recFiles, &engine), project));

        Track* trk = findTrack(project, "trk_vocal");
        REQUIRE(trk != nullptr);
        REQUIRE(!trk->regions.empty());

        // F34c s1 STRUCK, with the reason in
        // docs/superpowers/specs/notes/2026-09-06-f34c-sitting1-notes.md S3:
        //
        //     REQUIRE(rgn.takes.size() == 2);
        //     REQUIRE(rgn.activeTakeId == rgn.takes[1].takeId);
        //     REQUIRE(rgn.takes[1].source == TakeSource::Recorded);
        //
        // Those three said the punched audio becomes a second TAKE on the region
        // it punched into. That shape cannot deliver the milestone: a take swaps
        // the whole region's audio, so a four-beat punch into a twelve-beat take
        // leaves eight beats of silence. What is built instead cuts the window
        // out of the take underneath and drops the punch into the hole, which is
        // what F34c's own proof measures (the render carries the ORIGINAL either
        // side of the punch). They are struck rather than edited to agree with
        // the code.
        //
        // The punch is found by where it sits, not by an index: the reshape
        // rebuilds the track's region list, so nothing is at [0] by contract.
        auto punchIt = std::find_if(trk->regions.begin(), trk->regions.end(),
            [](const Region& r) { return std::abs(r.startBeat - 4.0) < 1e-6; });
        REQUIRE(punchIt != trk->regions.end());
        Region& rgn = *punchIt;

        // Assert equal-power crossfades established at boundaries
        REQUIRE(rgn.crossfadeShape == "equal_power");
        REQUIRE(rgn.fadeInBeats > 0.0);
        REQUIRE(rgn.fadeOutBeats > 0.0);

        // And the take underneath is still there either side of the punch: a
        // head that ends at or after punch-in, and a tail that starts at or
        // before punch-out.
        REQUIRE(trk->regions.size() == 3);
        int headCount = 0, tailCount = 0;
        for (const auto& r : trk->regions) {
            if (r.startBeat < 4.0 && r.startBeat + r.lengthBeats >= 4.0) ++headCount;
            if (r.startBeat <= 8.0 && r.startBeat + r.lengthBeats > 8.0) ++tailCount;
        }
        REQUIRE(headCount == 1);
        REQUIRE(tailCount == 1);
    }

    tempDir.deleteRecursively();
}
