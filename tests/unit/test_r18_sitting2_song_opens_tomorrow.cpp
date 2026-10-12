/*
 * test_r18_sitting2_song_opens_tomorrow.cpp
 * ==============================================================================
 * Unit tests for Milestone R18 Sitting 2: "A song opens tomorrow"
 * ==============================================================================
 */

#include <catch2/catch_test_macros.hpp>
#include <state/CommandVocabulary.h>
#include <state/StateModels.h>
#include <state/PathUtils.h>
#include <juce_core/juce_core.h>
#include <juce_audio_formats/juce_audio_formats.h>

using namespace MusiqueBox;

static juce::File createDummyWav(const juce::File& file) {
    file.getParentDirectory().createDirectory();
    if (file.existsAsFile()) file.deleteFile();
    
    juce::WavAudioFormat wavFormat;
    std::unique_ptr<juce::FileOutputStream> stream(file.createOutputStream());
    REQUIRE(stream != nullptr);
    
    std::unique_ptr<juce::AudioFormatWriter> writer(wavFormat.createWriterFor(stream.release(), 44100.0, 1, 16, {}, 0));
    REQUIRE(writer != nullptr);
    
    juce::AudioBuffer<float> buf(1, 44100);
    buf.clear();
    writer->writeFromAudioSampleBuffer(buf, 0, buf.getNumSamples());
    return file;
}

TEST_CASE("R18 Sitting 2: Audio import copies file to <project>/audio/ and stores relative path; moving project preserves region", "[r18_sitting2]") {
    juce::File tempOutsideDir = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("tocco_test_outside_" + juce::String(juce::Random::getSystemRandom().nextInt()));
    juce::File tempProjDir = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("tocco_test_proj_" + juce::String(juce::Random::getSystemRandom().nextInt()));
    
    juce::File externalWav = createDummyWav(tempOutsideDir.getChildFile("vocal_take.wav"));
    REQUIRE(externalWav.existsAsFile());

    ProjectState proj;
    juce::File projFile = tempProjDir.getChildFile("my_song.json");
    tempProjDir.createDirectory();
    proj.projectFilePath = projFile.getFullPathName().toStdString();

    AddTrackCommand addTrack("trk_1", "Vocals", TrackType::Audio);
    REQUIRE(addTrack.execute(proj));

    ImportAudioFileCommand importCmd("trk_1", externalWav.getFullPathName().toStdString(), 0.0, "rgn_1");
    REQUIRE(importCmd.execute(proj));

    // Assert region fileReference is relative path "audio/vocal_take.wav"
    REQUIRE(proj.tracks[0].regions[0].fileReference == "audio/vocal_take.wav");

    // Assert the copied audio file exists in projectDir/audio/vocal_take.wav
    juce::File copiedWav = tempProjDir.getChildFile("audio").getChildFile("vocal_take.wav");
    REQUIRE(copiedWav.existsAsFile());

    // Save project
    SaveProjectCommand saveCmd(proj.projectFilePath, nullptr);
    REQUIRE(saveCmd.execute(proj));
    REQUIRE(projFile.existsAsFile());

    // Move project folder to a new location
    juce::File movedProjDir = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("tocco_test_moved_proj_" + juce::String(juce::Random::getSystemRandom().nextInt()));
    REQUIRE(tempProjDir.moveFileTo(movedProjDir));

    // Load moved project
    juce::File movedProjFile = movedProjDir.getChildFile("my_song.json");
    REQUIRE(movedProjFile.existsAsFile());

    ProjectState loadedProj;
    LoadProjectCommand loadCmd(movedProjFile.getFullPathName().toStdString());
    REQUIRE(loadCmd.execute(loadedProj));

    REQUIRE(loadedProj.tracks.size() == 1);
    REQUIRE(loadedProj.tracks[0].regions.size() == 1);
    REQUIRE(loadedProj.tracks[0].regions[0].fileReference == "audio/vocal_take.wav");

    // Assert resolveAssetPath locates the file inside the moved project directory
    juce::File resolvedAsset = resolveAssetPath(loadedProj.tracks[0].regions[0].fileReference, loadedProj);
    REQUIRE(resolvedAsset.existsAsFile());
    REQUIRE(resolvedAsset.getFullPathName().toStdString().find(movedProjDir.getFullPathName().toStdString()) != std::string::npos);

    // Cleanup
    tempOutsideDir.deleteRecursively();
    movedProjDir.deleteRecursively();
}

TEST_CASE("R18 Sitting 2: Legacy absolute paths are migrated to relative <project>/audio/ on load", "[r18_sitting2]") {
    juce::File tempOutsideDir = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("tocco_test_legacy_out_" + juce::String(juce::Random::getSystemRandom().nextInt()));
    juce::File tempProjDir = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("tocco_test_legacy_proj_" + juce::String(juce::Random::getSystemRandom().nextInt()));

    juce::File legacyWav = createDummyWav(tempOutsideDir.getChildFile("legacy_vocal.wav"));
    REQUIRE(legacyWav.existsAsFile());

    tempProjDir.createDirectory();
    juce::File projFile = tempProjDir.getChildFile("legacy_song.json");

    // Construct project with absolute path in region fileReference
    ProjectState initialProj;
    initialProj.projectFilePath = projFile.getFullPathName().toStdString();
    Track trk;
    trk.id = "trk_1";
    trk.name = "Lead";
    trk.type = TrackType::Audio;
    Region rgn;
    rgn.id = "rgn_1";
    rgn.type = RegionType::Audio;
    rgn.fileReference = legacyWav.getFullPathName().toStdString();
    trk.regions.push_back(rgn);
    initialProj.tracks.push_back(trk);

    SaveProjectCommand saveCmd(initialProj.projectFilePath, nullptr);
    REQUIRE(saveCmd.execute(initialProj));

    // Load project and assert one-shot migration converted absolute path to relative "audio/legacy_vocal.wav"
    ProjectState loadedProj;
    LoadProjectCommand loadCmd(projFile.getFullPathName().toStdString());
    REQUIRE(loadCmd.execute(loadedProj));

    REQUIRE(loadedProj.tracks.size() == 1);
    REQUIRE(loadedProj.tracks[0].regions.size() == 1);
    REQUIRE(loadedProj.tracks[0].regions[0].fileReference == "audio/legacy_vocal.wav");
    REQUIRE(tempProjDir.getChildFile("audio").getChildFile("legacy_vocal.wav").existsAsFile());

    // Cleanup
    tempOutsideDir.deleteRecursively();
    tempProjDir.deleteRecursively();
}

TEST_CASE("R18 Sitting 2: Missing/unresolvable audio file produces warning but project loads intact", "[r18_sitting2]") {
    juce::File tempProjDir = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("tocco_test_missing_proj_" + juce::String(juce::Random::getSystemRandom().nextInt()));
    tempProjDir.createDirectory();
    juce::File projFile = tempProjDir.getChildFile("missing_test.json");

    ProjectState initialProj;
    initialProj.projectFilePath = projFile.getFullPathName().toStdString();
    
    Track trk1;
    trk1.id = "trk_1";
    trk1.name = "Audio Track";
    trk1.type = TrackType::Audio;
    Region rgn1;
    rgn1.id = "rgn_1";
    rgn1.type = RegionType::Audio;
    rgn1.fileReference = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("NonExistentDirectory_12345").getChildFile("missing_vocal.wav").getFullPathName().toStdString();
    trk1.regions.push_back(rgn1);
    initialProj.tracks.push_back(trk1);

    Track trk2;
    trk2.id = "trk_2";
    trk2.name = "Piano Track";
    trk2.type = TrackType::Midi;
    Region rgn2;
    rgn2.id = "rgn_2";
    rgn2.type = RegionType::Midi;
    MidiNote n;
    n.id = "n_1";
    n.pitch = 60;
    n.startBeat = 0.0;
    n.lengthBeats = 1.0;
    rgn2.midiNotes.push_back(n);
    trk2.regions.push_back(rgn2);
    initialProj.tracks.push_back(trk2);

    SaveProjectCommand saveCmd(initialProj.projectFilePath, nullptr);
    REQUIRE(saveCmd.execute(initialProj));

    // Load project: must succeed, keep MIDI notes intact, and set result message naming missing file
    ProjectState loadedProj;
    LoadProjectCommand loadCmd(projFile.getFullPathName().toStdString());
    REQUIRE(loadCmd.execute(loadedProj));

    REQUIRE(loadedProj.tracks.size() == 2);
    REQUIRE(loadedProj.tracks[1].regions[0].midiNotes.size() == 1);
    REQUIRE(loadedProj.tracks[1].regions[0].midiNotes[0].pitch == 60);

    std::string resultMsg = loadCmd.getResultMessage();
    REQUIRE_FALSE(resultMsg.empty());
    REQUIRE(resultMsg.find("missing_vocal.wav") != std::string::npos);

    // Cleanup
    tempProjDir.deleteRecursively();
}

TEST_CASE("R18 Sitting 2: Over-nested JSON (>500 depth) is refused by name without crashing", "[r18_sitting2]") {
    juce::File tempProjDir = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("tocco_test_nesting_" + juce::String(juce::Random::getSystemRandom().nextInt()));
    tempProjDir.createDirectory();
    juce::File projFile = tempProjDir.getChildFile("deep_nesting.json");

    std::string deepJson;
    for (int i = 0; i < 600; ++i) {
        deepJson += "{\"node\":";
    }
    deepJson += "1";
    for (int i = 0; i < 600; ++i) {
        deepJson += "}";
    }

    projFile.replaceWithText(deepJson);

    ProjectState tempProj;
    LoadProjectCommand loadCmd(projFile.getFullPathName().toStdString());
    REQUIRE_FALSE(loadCmd.execute(tempProj));
    REQUIRE(loadCmd.getErrorMessage().find("nesting depth") != std::string::npos);

    // Cleanup
    tempProjDir.deleteRecursively();
}
