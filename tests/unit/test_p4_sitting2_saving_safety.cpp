#include <catch2/catch_test_macros.hpp>
#include <juce_core/juce_core.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <state/StateModels.h>
#include <state/CommandVocabulary.h>
#include <state/UndoStack.h>
#include <state/PathUtils.h>

using namespace MusiqueBox;

static void createDummyWavFile(const juce::File& file, int numSamples = 44100) {
    if (!file.getParentDirectory().exists()) {
        file.getParentDirectory().createDirectory();
    }
    if (file.existsAsFile()) {
        file.deleteFile();
    }
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::FileOutputStream> out(file.createOutputStream());
    REQUIRE(out != nullptr);
    std::unique_ptr<juce::AudioFormatWriter> writer(wav.createWriterFor(out.release(), 44100.0, 1, 16, {}, 0));
    REQUIRE(writer != nullptr);
    juce::AudioBuffer<float> buffer(1, numSamples);
    buffer.clear();
    for (int i = 0; i < numSamples; ++i) {
        buffer.setSample(0, i, std::sin(2.0f * 3.14159265f * 440.0f * (float)i / 44100.0f));
    }
    writer->writeFromAudioSampleBuffer(buffer, 0, numSamples);
}

TEST_CASE("P4 Sitting 2: Save preserves multi-take audio files across GC", "[p4][saving][gc]") {
    juce::File tempDir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                         .getChildFile("tocco_p4_s2_test_" + juce::String(juce::Random::getSystemRandom().nextInt()));
    tempDir.createDirectory();
    
    juce::File projectFile = tempDir.getChildFile("project.tocco");
    juce::File genDir = tempDir.getChildFile(".generated");
    genDir.createDirectory();

    juce::File take1File = genDir.getChildFile("take_1.wav");
    juce::File take2File = genDir.getChildFile("take_2.wav");
    juce::File take3File = genDir.getChildFile("take_3.wav");

    createDummyWavFile(take1File);
    createDummyWavFile(take2File);
    createDummyWavFile(take3File);

    ProjectState project;
    project.projectFilePath = projectFile.getFullPathName().toStdString();
    
    Track track;
    track.id = "track_1";
    track.name = "Vocal Track";
    track.type = TrackType::Audio;

    Region region;
    region.id = "region_1";
    region.type = RegionType::Audio;
    region.startBeat = 0.0;
    region.lengthBeats = 4.0;
    region.fileReference = take1File.getFullPathName().toStdString();

    Take t1;
    t1.takeId = "take_1";
    t1.label = "Take 1";
    t1.fileReference = take1File.getFullPathName().toStdString();

    Take t2;
    t2.takeId = "take_2";
    t2.label = "Take 2";
    t2.fileReference = take2File.getFullPathName().toStdString();

    Take t3;
    t3.takeId = "take_3";
    t3.label = "Take 3";
    t3.fileReference = take3File.getFullPathName().toStdString();

    region.takes = {t1, t2, t3};
    region.activeTakeId = "take_1";
    track.regions.push_back(region);
    project.tracks.push_back(track);

    UndoStack undoStack;
    SaveProjectCommand saveCmd(project.projectFilePath, &undoStack);
    REQUIRE(saveCmd.execute(project));

    // Rule 25 Proof: Expect exact count 3 take files on disk after save (from created count, not GC bookkeeping)
    REQUIRE(take1File.existsAsFile());
    REQUIRE(take2File.existsAsFile());
    REQUIRE(take3File.existsAsFile());

    tempDir.deleteRecursively();
}

TEST_CASE("P4 Sitting 2: Save preserves deleted regions in undo stack across GC", "[p4][saving][undo]") {
    juce::File tempDir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                         .getChildFile("tocco_p4_s2_undo_" + juce::String(juce::Random::getSystemRandom().nextInt()));
    tempDir.createDirectory();
    
    juce::File projectFile = tempDir.getChildFile("project.tocco");
    juce::File genDir = tempDir.getChildFile(".generated");
    genDir.createDirectory();

    juce::File audioFile = genDir.getChildFile("deleted_region_take.wav");
    createDummyWavFile(audioFile);

    ProjectState project;
    project.projectFilePath = projectFile.getFullPathName().toStdString();

    Track track;
    track.id = "track_1";
    track.type = TrackType::Audio;

    Region region;
    region.id = "region_del";
    region.type = RegionType::Audio;
    region.fileReference = audioFile.getFullPathName().toStdString();
    
    Take t;
    t.takeId = "take_del";
    t.fileReference = audioFile.getFullPathName().toStdString();
    region.takes = {t};
    region.activeTakeId = "take_del";

    track.regions.push_back(region);
    project.tracks.push_back(track);

    UndoStack undoStack;
    
    // Delete region via UndoStack
    auto delCmd = std::make_unique<DeleteRegionCommand>("region_del");
    REQUIRE(undoStack.executeCommand(std::move(delCmd), project));
    REQUIRE(project.tracks[0].regions.empty());

    // Save project while region is deleted in active project but present in undo stack
    SaveProjectCommand saveCmd(project.projectFilePath, &undoStack);
    REQUIRE(saveCmd.execute(project));

    // Assert that the audio file was not permanently destroyed during GC (either preserved or moved to .trash)
    juce::File trashFile = genDir.getChildFile(".trash").getChildFile("deleted_region_take.wav");
    bool preserved = audioFile.existsAsFile() || trashFile.existsAsFile();
    REQUIRE(preserved);

    // Undo delete region
    REQUIRE(undoStack.undo(project));
    REQUIRE(project.tracks[0].regions.size() == 1);
    REQUIRE(project.tracks[0].regions[0].id == "region_del");

    // Re-resolve restored region's file and assert it exists & is non-silent
    juce::File restoredFile = resolveAssetPath(project.tracks[0].regions[0].fileReference, project);
    REQUIRE(restoredFile.existsAsFile());
    REQUIRE(restoredFile.getSize() > 44);

    tempDir.deleteRecursively();
}

TEST_CASE("P4 Sitting 2: Backup failure prevents original project file deletion and names target", "[p4][saving][backup]") {
    juce::File tempDir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                         .getChildFile("tocco_p4_s2_backup_" + juce::String(juce::Random::getSystemRandom().nextInt()));
    tempDir.createDirectory();
    
    juce::File projectFile = tempDir.getChildFile("project.tocco");
    {
        std::unique_ptr<juce::FileOutputStream> out(projectFile.createOutputStream());
        out->writeText("{\"version\":1}", false, false, nullptr);
    }
    REQUIRE(projectFile.existsAsFile());

    // Create .backups directory as a file so directory creation / backup file creation fails
    juce::File backupsDir = tempDir.getChildFile(".backups");
    {
        std::unique_ptr<juce::FileOutputStream> out(backupsDir.createOutputStream());
        out->writeText("blocker", false, false, nullptr);
    }

    ProjectState project;
    project.projectFilePath = projectFile.getFullPathName().toStdString();

    SaveProjectCommand saveCmd(project.projectFilePath, nullptr);
    bool result = saveCmd.execute(project);

    REQUIRE_FALSE(result);
    REQUIRE(projectFile.existsAsFile()); // Original file MUST still exist!
    REQUIRE(saveCmd.getErrorMessage().find(projectFile.getFullPathName().toStdString()) != std::string::npos);

    tempDir.deleteRecursively();
}
