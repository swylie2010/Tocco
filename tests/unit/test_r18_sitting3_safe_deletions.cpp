/*
 * test_r18_sitting3_safe_deletions.cpp
 * ==============================================================================
 * Unit tests for Milestone R18 Sitting 3: "Nothing is deleted before its replacement exists"
 * ==============================================================================
 */

#include <catch2/catch_test_macros.hpp>
#include <state/CommandVocabulary.h>
#include <state/StateModels.h>
#include <state/PathUtils.h>
#include <engine/AudioEngine.h>
#include <ui/MainComponent.h>
#include <juce_core/juce_core.h>
#include <juce_audio_formats/juce_audio_formats.h>

#include "TestFixtures.h"

using namespace MusiqueBox;

static juce::File createDummyWavFile(const juce::File& file, int numSamples = 44100) {
    file.getParentDirectory().createDirectory();
    if (file.existsAsFile()) file.deleteFile();
    
    juce::WavAudioFormat wavFormat;
    std::unique_ptr<juce::FileOutputStream> stream(file.createOutputStream());
    if (!stream) return juce::File();
    
    std::unique_ptr<juce::AudioFormatWriter> writer(wavFormat.createWriterFor(stream.release(), 44100.0, 1, 16, {}, 0));
    if (!writer) return juce::File();
    
    juce::AudioBuffer<float> buf(1, numSamples);
    buf.clear();
    writer->writeFromAudioSampleBuffer(buf, 0, buf.getNumSamples());
    return file;
}

static juce::File createHeaderOnlyOrphanWav(const juce::File& file) {
    file.getParentDirectory().createDirectory();
    if (file.existsAsFile()) file.deleteFile();

    juce::WavAudioFormat wavFormat;
    std::unique_ptr<juce::FileOutputStream> stream(file.createOutputStream());
    if (!stream) return juce::File();

    std::unique_ptr<juce::AudioFormatWriter> writer(wavFormat.createWriterFor(stream.release(), 44100.0, 1, 16, {}, 0));
    if (!writer) return juce::File();
    writer.reset();
    return file;
}

TEST_CASE("R18 Sitting 3: loadProjectFromFile returns false on corrupt file and preserves autosave", "[r18_sitting3]") {
    juce::File tempDir = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("tocco_test_r18_s3_autosave_" + juce::String(juce::Random::getSystemRandom().nextInt()));
    tempDir.createDirectory();

    juce::File corruptAutosave = tempDir.getChildFile("test.tocco.autosave");
    corruptAutosave.replaceWithText("{ invalid json payload !!!");

    ProjectState dummyProj;
    auto dummyEngineOwner = TestFixtures::makeEngine();
    AudioEngine& dummyEngine = *dummyEngineOwner;
    UndoStack dummyUndo;
    auto mainCompOwner = TestFixtures::makeMainComponent(dummyProj, dummyEngine, dummyUndo);
    MainComponent& mainComp = *mainCompOwner;
    bool success = mainComp.loadProjectFromFile(corruptAutosave);

    REQUIRE_FALSE(success);
    REQUIRE(corruptAutosave.existsAsFile());

    tempDir.deleteRecursively();
}

TEST_CASE("R18 Sitting 3: RenderToFileCommand renders to temp file and leaves target mixdown intact on cancel", "[r18_sitting3]") {
    juce::File tempDir = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("tocco_test_r18_s3_render_" + juce::String(juce::Random::getSystemRandom().nextInt()));
    tempDir.createDirectory();

    juce::File targetWav = tempDir.getChildFile("my_mix.wav");
    targetWav.replaceWithText("ORIGINAL_MIXDOWN_CONTENT_DO_NOT_DELETE");

    ProjectState proj;
    AddTrackCommand addTrack("trk_1", "Synth", TrackType::Midi);
    REQUIRE(addTrack.execute(proj));

    // Execute render with a cancellation callback that returns true (cancelled)
    RenderToFileCommand cancelledRender(
        targetWav.getFullPathName().toStdString(),
        0.0, 4.0, 44100, 16, "wav", 256,
        []() { return true; }
    );

    bool result = cancelledRender.execute(proj);
    REQUIRE_FALSE(result);

    // Target file must exist and contain original untouched content!
    REQUIRE(targetWav.existsAsFile());
    REQUIRE(targetWav.loadFileAsString().toStdString() == "ORIGINAL_MIXDOWN_CONTENT_DO_NOT_DELETE");

    // Temp file should not linger
    juce::File tempRenderFile = tempDir.getChildFile("my_mix.render.tmp.wav");
    REQUIRE_FALSE(tempRenderFile.existsAsFile());

    // Execute render without cancellation (success)
    RenderToFileCommand validRender(
        targetWav.getFullPathName().toStdString(),
        0.0, 4.0, 44100, 16, "wav", 256,
        []() { return false; }
    );

    bool validResult = validRender.execute(proj);
    REQUIRE(validResult);
    REQUIRE(targetWav.existsAsFile());
    REQUIRE(targetWav.getSize() > 100);
    REQUIRE_FALSE(tempRenderFile.existsAsFile());

    tempDir.deleteRecursively();
}

TEST_CASE("R18 Sitting 3: SaveProjectCommand requires undoStack parameter and protects undo-referenced audio assets", "[r18_sitting3]") {
    juce::File tempDir = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("tocco_test_r18_s3_save_" + juce::String(juce::Random::getSystemRandom().nextInt()));
    tempDir.createDirectory();

    juce::File projFile = tempDir.getChildFile("project.json");
    juce::File genDir = tempDir.getChildFile("generated_audio");
    genDir.createDirectory();

    juce::File referencedAudio = createDummyWavFile(genDir.getChildFile("render_take_1.wav"));
    REQUIRE(referencedAudio.existsAsFile());

    ProjectState proj;
    proj.projectFilePath = projFile.getFullPathName().toStdString();

    UndoStack stack;
    struct DummyUndoableCommand : public Command {
        std::string refPath;
        explicit DummyUndoableCommand(std::string path) : refPath(path) {}
        bool execute(ProjectState&) override { return true; }
        bool undo(ProjectState&) override { return true; }
        std::string getName() const override { return "Dummy"; }
        void collectReferencedFiles(std::vector<std::string>& outFiles, const ProjectState&) const override {
            outFiles.push_back(refPath);
        }
    };
    stack.executeDirect(std::make_unique<DummyUndoableCommand>(referencedAudio.getFullPathName().toStdString()), proj);

    SaveProjectCommand saveCmd(projFile.getFullPathName().toStdString(), &stack);
    REQUIRE(saveCmd.execute(proj));

    // Referenced audio file must NOT have been moved to trash or deleted by GC!
    REQUIRE(referencedAudio.existsAsFile());

    tempDir.deleteRecursively();
}

TEST_CASE("R18 Sitting 3: AudioEngine reports one start writer and keeps only the next pass ready", "[r18_sitting3]") {
    juce::File tempDir = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("tocco_test_r18_s3_engine_" + juce::String(juce::Random::getSystemRandom().nextInt()));
    tempDir.deleteRecursively();
    tempDir.createDirectory();

    juce::File recordWav = tempDir.getChildFile("lead_vocal.wav");

    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    engine.prepareToPlay(44100.0, 512);

    std::map<std::string, AudioEngine::RecordingFileInfo> recInfo;
    recInfo["trk_vox"] = { recordWav.getFullPathName().toStdString(), 0 };

    auto startResult = engine.startAudioRecording(recInfo, 0.0);
    REQUIRE(startResult.success);
    REQUIRE(startResult.trackResults.size() == 1);
    REQUIRE(startResult.trackResults[0].writersCreated == 1);

    // R25's RT-safe rollover contract keeps exactly the next pass ready before
    // recording begins. The public start result still reports only the writer
    // created for the requested take; later passes remain lazy.
    juce::File pass2File = tempDir.getChildFile("lead_vocal_pass_2.wav");
    juce::File pass16File = tempDir.getChildFile("lead_vocal_pass_16.wav");
    REQUIRE(pass2File.existsAsFile());
    REQUIRE_FALSE(pass16File.existsAsFile());

    std::vector<AudioEngine::RecordedAudioFile> recordedFiles;
    engine.stopAudioRecording(recordedFiles);

    tempDir.deleteRecursively();
}

TEST_CASE("R18 Sitting 3: AudioEngine::sweepOrphanPassFiles removes zero-audio orphans while keeping valid takes", "[r18_sitting3]") {
    juce::File tempDir = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("tocco_test_r18_s3_sweep_" + juce::String(juce::Random::getSystemRandom().nextInt()));
    tempDir.createDirectory();

    juce::File mainTake = createDummyWavFile(tempDir.getChildFile("guitar.wav"), 44100);
    juce::File orphanPass2 = createHeaderOnlyOrphanWav(tempDir.getChildFile("guitar_pass_2.wav"));
    juce::File validPass3 = createDummyWavFile(tempDir.getChildFile("guitar_pass_3.wav"), 22050);

    REQUIRE(mainTake.existsAsFile());
    REQUIRE(orphanPass2.existsAsFile());
    REQUIRE(orphanPass2.getSize() <= 104);
    REQUIRE(validPass3.existsAsFile());
    REQUIRE(validPass3.getSize() > 104);

    std::vector<std::string> removedPaths;
    int sweptCount = AudioEngine::sweepOrphanPassFiles(tempDir, &removedPaths);

    REQUIRE(sweptCount == 1);
    REQUIRE(removedPaths.size() == 1);
    REQUIRE(removedPaths[0] == orphanPass2.getFullPathName().toStdString());

    REQUIRE(mainTake.existsAsFile());
    REQUIRE_FALSE(orphanPass2.existsAsFile());
    REQUIRE(validPass3.existsAsFile());

    tempDir.deleteRecursively();
}
