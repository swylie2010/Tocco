/**
 * test_f41_sitting1_finish_and_publish.cpp
 *
 * Rule 25 Catch2 proof suite for Milestone F41 Sitting 1:
 * - Export destinations loaded as data from assets/destinations/*.json
 * - Song Card provenance record matching tagged regions (sung vs generated parts)
 * - Project archiving: collects external audio into relative-path bundle, moves directory,
 *   and asserts every audio region resolves and loads cleanly
 * - One Finish action (PublishSongCommand): master render, loudness measurement, format delivery
 */

#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>
#include <state/DestinationRegistry.h>
#include <state/SongCard.h>
#include <state/PublishService.h>
#include <state/CommandVocabulary.h>
#include <state/PathUtils.h>
#include <shadow/ShadowState.h>
#include <juce_core/juce_core.h>

using namespace MusiqueBox;

TEST_CASE("F41 Sitting 1: Export Destinations data registry", "[f41] [f41_sitting1] [destinations]") {
    std::string tempDir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                              .getChildFile("tocco_f41_dest_tests_" + std::to_string(juce::Random::getSystemRandom().nextInt()))
                              .getFullPathName().toStdString();
    juce::File(tempDir).createDirectory();

    SECTION("Scan custom directory and register destination JSONs") {
        juce::File destDir(tempDir);
        juce::File customJson = destDir.getChildFile("custom_dest.json");
        std::string jsonText = R"({
            "id": "custom_test_dest",
            "name": "Custom Test Target",
            "type": "folder",
            "default_folder": "test_exports",
            "format": "mp3",
            "bit_depth": 24,
            "bitrate_kbps": 320,
            "target_loudness_lufs": -14.0,
            "description": "Test destination description"
        })";
        customJson.replaceWithText(jsonText);

        DestinationRegistry& reg = DestinationRegistry::getInstance();
        reg.clearForTesting();
        reg.scanDestinationsDirectory(destDir);

        DestinationDefinition def;
        REQUIRE(reg.findDestination("custom_test_dest", def));
        REQUIRE(def.name == "Custom Test Target");
        REQUIRE(def.format == "mp3");
        REQUIRE(def.bitDepth == 24);
        REQUIRE(def.bitrateKbps == 320);
        REQUIRE(def.targetLoudnessLufs == -14.0f);
    }

    juce::File(tempDir).deleteRecursively();
}

TEST_CASE("F41 Sitting 1: Song Card provenance and generated-part tagging", "[f41] [f41_sitting1] [songcard]") {
    ProjectState project;
    project.bpm = 128.0;
    project.keyRoot = "G";
    project.keyScale = "minor";

    Track trk1;
    trk1.id = "trk_1";
    trk1.name = "Lead Vocal";

    Region reg1;
    reg1.id = "reg_1";
    reg1.name = "Chorus Take 1";
    reg1.voiceId = "fable-soprano-v1";
    reg1.serviceId = "singing_voice";
    reg1.capabilityName = "singing";
    trk1.regions.push_back(reg1);
    project.tracks.push_back(trk1);

    Track trk2;
    trk2.id = "trk_2";
    trk2.name = "Synth Lead";

    Region reg2;
    reg2.id = "reg_2";
    reg2.name = "Generated Arp";
    reg2.isGenerated = true;
    trk2.regions.push_back(reg2);
    project.tracks.push_back(trk2);

    AudioMeasurements meas;
    meas.durationSeconds = 120.0;
    meas.durationBeats = 256.0;
    meas.peakDbFS = -1.2f;
    meas.rmsDbFS = -14.5f;

    SongCard card = SongCard::createFromProject(project, meas, "My Epic Song");

    REQUIRE(card.title == "My Epic Song");
    REQUIRE(card.bpm == 128.0);
    REQUIRE(card.keyRoot == "G");
    REQUIRE(card.keyScale == "minor");
    REQUIRE(card.generatedParts.size() == 2);

    bool foundSung = false;
    bool foundGen = false;
    for (const auto& part : card.generatedParts) {
        if (part.regionId == "reg_1") {
            foundSung = true;
            REQUIRE(part.isSung);
            REQUIRE(part.voiceId == "fable-soprano-v1");
        }
        if (part.regionId == "reg_2") {
            foundGen = true;
            REQUIRE(part.isGenerated);
        }
    }
    REQUIRE(foundSung);
    REQUIRE(foundGen);
}

TEST_CASE("F41 Sitting 1: Project archive relative-path portability proof", "[f41] [f41_sitting1] [archive]") {
    std::string tempBase = juce::File::getSpecialLocation(juce::File::tempDirectory)
                               .getChildFile("tocco_f41_archive_tests_" + std::to_string(juce::Random::getSystemRandom().nextInt()))
                               .getFullPathName().toStdString();
    juce::File(tempBase).createDirectory();

    std::string extAudioDir = tempBase + "/outside_audio";
    juce::File(extAudioDir).createDirectory();
    std::string extSamplePath = extAudioDir + "/external_vocal.wav";
    juce::File(extSamplePath).replaceWithText("dummy audio content for testing archive");

    ProjectState project;
    // R21 s1: exports must land inside a permitted root, so the scratch folder this
    // fixture writes into is the project's own sandbox root.
    project.sandboxProjectRoot = tempBase;
    Track trk;
    trk.id = "t1";
    trk.name = "Vocals";

    Region reg;
    reg.id = "r1";
    reg.name = "Vocal Region";
    reg.type = RegionType::Audio;
    reg.fileReference = extSamplePath; // External audio path outside project folder
    for (int i = 1; i <= 3; ++i) {
        auto takeFile = juce::File(extAudioDir).getChildFile("take_" + juce::String(i) + ".wav");
        REQUIRE(takeFile.replaceWithText("take " + juce::String(i)));
        Take take;
        take.takeId = "take_" + std::to_string(i);
        take.fileReference = takeFile.getFullPathName().toStdString();
        reg.takes.push_back(take);
    }
    trk.regions.push_back(reg);
    project.tracks.push_back(trk);
    auto reference = juce::File(extAudioDir).getChildFile("reference.wav");
    REQUIRE(reference.replaceWithText("reference"));
    project.referenceTrackPath = reference.getFullPathName().toStdString();

    ArchiveParams params;
    params.destinationFolder = tempBase;
    params.archiveName = "TestSongArchive";

    ArchiveResult res = PublishService::archiveProject(project, params);
    REQUIRE(res.success);
    REQUIRE(res.assetCountCopied == 5);
    REQUIRE(juce::File(res.projectFilePath).existsAsFile());

    // Move entire archive to a new location
    std::string movedArchiveDir = tempBase + "/moved_archives/TestSongArchive";
    juce::File movedDest(movedArchiveDir);
    movedDest.getParentDirectory().createDirectory();
    REQUIRE(juce::File(res.archiveDirectoryPath).moveFileTo(movedDest));
    REQUIRE(movedDest.isDirectory());

    std::string movedMbxPath = movedArchiveDir + "/TestSongArchive.mbx";
    ProjectState loadedProject;
    juce::File movedMbxFile(movedMbxPath);
    REQUIRE(movedMbxFile.existsAsFile());
    std::string jsonContent = movedMbxFile.loadFileAsString().toStdString();
    REQUIRE(deserializeProject(jsonContent, loadedProject));
    loadedProject.projectFilePath = movedMbxPath;
    loadedProject.sandboxProjectRoot = movedArchiveDir;
    REQUIRE(loadedProject.tracks.size() == 1);
    REQUIRE(loadedProject.tracks[0].regions.size() == 1);

    std::string relPath = loadedProject.tracks[0].regions[0].fileReference;
    juce::File resolvedFile = resolveAssetPath(relPath, loadedProject);
    REQUIRE(resolvedFile.existsAsFile());
    REQUIRE(resolvedFile.loadFileAsString() == "dummy audio content for testing archive");
    REQUIRE(loadedProject.tracks[0].regions[0].takes.size() == 3);
    for (const auto& take : loadedProject.tracks[0].regions[0].takes)
        REQUIRE(resolveAssetPath(take.fileReference, loadedProject).existsAsFile());
    REQUIRE(resolveAssetPath(loadedProject.referenceTrackPath, loadedProject).existsAsFile());

    juce::File(tempBase).deleteRecursively();
}

TEST_CASE("F41 Sitting 1: PublishSongCommand master export and song card delivery", "[f41] [f41_sitting1] [publish]") {
    std::string tempDir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                              .getChildFile("tocco_f41_pub_tests_" + std::to_string(juce::Random::getSystemRandom().nextInt()))
                              .getFullPathName().toStdString();
    juce::File(tempDir).createDirectory();

    ProjectState project;
    project.bpm = 120.0;
    // R21 s1: exports must land inside a permitted root, so the scratch folder this
    // fixture writes into is the project's own sandbox root.
    project.sandboxProjectRoot = tempDir;

    Track trk;
    trk.id = "trk_1";
    trk.name = "Master Instrument";

    Region reg;
    reg.id = "reg_1";
    reg.type = RegionType::Midi;
    reg.startBeat = 0.0;
    reg.lengthBeats = 4.0;
    reg.midiNotes.push_back({"n1", 60, 0.0, 1.0, 0.8f});
    trk.regions.push_back(reg);
    project.tracks.push_back(trk);

    PublishParams params;
    params.destinationFolder = tempDir;
    params.format = "wav";
    params.archiveProject = true;

    PublishSongCommand cmd(params);
    REQUIRE(cmd.execute(project));

    PublishResult res = cmd.getLastResult();
    REQUIRE(res.success);
    REQUIRE(juce::File(res.exportedAudioPath).existsAsFile());
    REQUIRE(juce::File(res.songCardDirectoryPath).getChildFile("song_card.json").existsAsFile());
    REQUIRE(juce::File(res.songCardDirectoryPath).getChildFile("SONG_CARD.md").existsAsFile());
    REQUIRE(res.archiveResult.success);

    // F40c: a failed optional stem delivery makes the whole publish result red.
    ProjectState muted = project;
    muted.tracks.front().isMuted = true;
    PublishParams stemParams = params;
    stemParams.archiveProject = false;
    stemParams.exportStems = true;
    auto failedStems = PublishService::publishSong(muted, stemParams);
    REQUIRE_FALSE(failedStems.success);
    REQUIRE(failedStems.errorMessage.find("Stem export failed") != std::string::npos);

    // Requirement-derived proof: 96 beats / 120 BPM * 60 = exactly 48 seconds.
    project.tracks.front().regions.front().lengthBeats = 96.0;
    PublishParams wholeParams = params;
    wholeParams.archiveProject = false;
    wholeParams.sampleRate = 48000;
    auto whole = PublishService::publishSong(project, wholeParams);
    REQUIRE(whole.success);
    REQUIRE(whole.songCard.durationBeats == 96.0);
    REQUIRE(whole.songCard.durationSeconds == Catch::Approx(48.0).margin(0.001));
    REQUIRE(whole.songCard.sampleRate == 48000);

    ProjectState empty;
    empty.sandboxProjectRoot = tempDir;
    auto emptyResult = PublishService::publishSong(empty, wholeParams);
    REQUIRE_FALSE(emptyResult.success);
    REQUIRE(emptyResult.errorMessage.find("no regions") != std::string::npos);

    AudioMeasurements measured;
    project.tempoMap.events = {{"tempo_1", 0.0, 120.0, TempoCurveType::Step},
                               {"tempo_2", 48.0, 90.0, TempoCurveType::Step}};
    auto tempoCard = SongCard::createFromProject(project, measured, "Tempo Song", 48000);
    REQUIRE(tempoCard.tempoMinBpm == 90.0);
    REQUIRE(tempoCard.tempoMaxBpm == 120.0);
    REQUIRE(tempoCard.tempoChangeCount == 1);
    REQUIRE(tempoCard.tempoSummary.find("90") != std::string::npos);
    REQUIRE(tempoCard.tempoSummary.find("120") != std::string::npos);

    juce::File(tempDir).deleteRecursively();
}
