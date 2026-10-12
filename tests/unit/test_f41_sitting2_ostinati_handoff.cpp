/**
 * test_f41_sitting2_ostinati_handoff.cpp
 *
 * Rule 25 Catch2 proof suite for Milestone F41 Sitting 2:
 * - ostinati_project_id round-tripping in .mbx JSON serialization
 * - export_lyrics structured JSON generation with exact syllable timing calculations
 * - export_for_ostinati complete handoff bundle (master audio, stems, lyrics, song card, archive)
 */

#include <catch2/catch_test_macros.hpp>
#include <state/PublishService.h>
#include <state/CommandVocabulary.h>
#include <state/PathUtils.h>
#include <shadow/ShadowState.h>
#include <juce_core/juce_core.h>

using namespace MusiqueBox;

TEST_CASE("F41 Sitting 2: ostinati_project_id round-tripping in project JSON", "[f41] [f41_sitting2] [ostinati_header]") {
    ProjectState proj1;
    proj1.bpm = 118.0;
    proj1.ostinatiProjectId = "ost_project_998877";

    Track t1;
    t1.id = "t1";
    t1.name = "Vocal Track";
    proj1.tracks.push_back(t1);

    std::string jsonStr = serializeProject(proj1, 0.0, false);
    REQUIRE(jsonStr.find("ostinati_project_id") != std::string::npos);
    REQUIRE(jsonStr.find("ost_project_998877") != std::string::npos);

    ProjectState loadedProj1;
    REQUIRE(deserializeProject(jsonStr, loadedProj1));
    REQUIRE(loadedProj1.ostinatiProjectId == "ost_project_998877");

    // Project without Ostinati ID loads cleanly with empty string
    ProjectState proj2;
    proj2.bpm = 120.0;
    std::string jsonStr2 = serializeProject(proj2, 0.0, false);
    REQUIRE(jsonStr2.find("ostinati_project_id") == std::string::npos);

    ProjectState loadedProj2;
    REQUIRE(deserializeProject(jsonStr2, loadedProj2));
    REQUIRE(loadedProj2.ostinatiProjectId.empty());
}

TEST_CASE("F41 Sitting 2: LyricMapper export_lyrics structured JSON and beat timings", "[f41] [f41_sitting2] [export_lyrics]") {
    std::string tempDir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                              .getChildFile("tocco_f41_lyric_tests_" + std::to_string(juce::Random::getSystemRandom().nextInt()))
                              .getFullPathName().toStdString();
    juce::File(tempDir).createDirectory();

    ProjectState project;
    project.bpm = 120.0; // 0.5 seconds per beat
    // R21 s1: exports must land inside a permitted root, so the scratch folder this
    // fixture writes into is the project's own sandbox root.
    project.sandboxProjectRoot = tempDir;
    project.timeSignatureNumerator = 4;
    project.timeSignatureDenominator = 4;
    project.ostinatiProjectId = "ost_lyric_test_123";

    Track trk;
    trk.id = "trk_vocals";
    trk.name = "Lead Vocals";

    Region reg;
    reg.id = "reg_verse1";
    reg.name = "Verse 1";
    reg.startBeat = 2.0; // 1.0 second offset

    MidiNote n1;
    n1.id = "n1";
    n1.pitch = 64;
    n1.startBeat = 0.0; // Abs beat 2.0 -> 1.0s
    n1.lengthBeats = 1.0; // 0.5s duration
    n1.lyric = "Hel-";
    n1.isMelisma = false;
    reg.midiNotes.push_back(n1);

    MidiNote n2;
    n2.id = "n2";
    n2.pitch = 67;
    n2.startBeat = 1.0; // Abs beat 3.0 -> 1.5s
    n2.lengthBeats = 2.0; // 1.0s duration
    n2.lyric = "lo";
    n2.isMelisma = false;
    reg.midiNotes.push_back(n2);

    trk.regions.push_back(reg);
    project.tracks.push_back(trk);

    ExportLyricsParams params;
    params.destinationFolder = tempDir;
    params.filename = "test_lyrics.json";

    ExportLyricsCommand cmd(params);
    REQUIRE(cmd.execute(project));

    ExportLyricsResult res = cmd.getLastResult();
    REQUIRE(res.success);
    REQUIRE(res.syllableCount == 2);

    juce::File jsonFile(res.lyricsFilePath);
    REQUIRE(jsonFile.existsAsFile());

    auto parsed = juce::JSON::parse(jsonFile.loadFileAsString());
    REQUIRE(!parsed.isVoid());
    REQUIRE(parsed.isObject());

    auto* obj = parsed.getDynamicObject();
    REQUIRE(obj->getProperty("ostinati_project_id").toString() == "ost_lyric_test_123");
    REQUIRE(static_cast<double>(obj->getProperty("bpm")) == 120.0);
    REQUIRE(obj->getProperty("time_signature").toString() == "4/4");
    REQUIRE(static_cast<int>(obj->getProperty("total_syllables")) == 2);

    auto* tracksArr = obj->getProperty("tracks").getArray();
    REQUIRE(tracksArr != nullptr);
    REQUIRE(tracksArr->size() == 1);

    auto* trkObj = tracksArr->getReference(0).getDynamicObject();
    REQUIRE(trkObj->getProperty("track_id").toString() == "trk_vocals");

    auto* sylsArr = trkObj->getProperty("syllables").getArray();
    REQUIRE(sylsArr != nullptr);
    REQUIRE(sylsArr->size() == 2);

    auto* s1 = sylsArr->getReference(0).getDynamicObject();
    REQUIRE(s1->getProperty("note_id").toString() == "n1");
    REQUIRE(s1->getProperty("syllable").toString() == "Hel-");
    REQUIRE(static_cast<double>(s1->getProperty("start_beat")) == 2.0);
    REQUIRE(static_cast<double>(s1->getProperty("start_time_seconds")) == 1.0);
    REQUIRE(static_cast<double>(s1->getProperty("duration_seconds")) == 0.5);

    auto* s2 = sylsArr->getReference(1).getDynamicObject();
    REQUIRE(s2->getProperty("note_id").toString() == "n2");
    REQUIRE(s2->getProperty("syllable").toString() == "lo");
    REQUIRE(static_cast<double>(s2->getProperty("start_beat")) == 3.0);
    REQUIRE(static_cast<double>(s2->getProperty("start_time_seconds")) == 1.5);
    REQUIRE(static_cast<double>(s2->getProperty("duration_seconds")) == 1.0);

    juce::File(tempDir).deleteRecursively();
}

TEST_CASE("F41 Sitting 2: ExportForOstinatiCommand bundle delivery proof", "[f41] [f41_sitting2] [export_ostinati]") {
    std::string tempDir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                              .getChildFile("tocco_f41_ostinati_bundle_tests_" + std::to_string(juce::Random::getSystemRandom().nextInt()))
                              .getFullPathName().toStdString();
    juce::File(tempDir).createDirectory();

    ProjectState project;
    project.bpm = 120.0;
    project.projectFilePath = tempDir + "/MyMasterSong.mbx";

    Track trk1;
    trk1.id = "trk_1";
    trk1.name = "Vocals";

    Region reg1;
    reg1.id = "reg_1";
    reg1.type = RegionType::Midi;
    reg1.startBeat = 0.0;
    reg1.lengthBeats = 4.0;
    reg1.midiNotes.push_back({"n1", 60, 0.0, 1.0, 0.8f, 0.0, "La"});
    trk1.regions.push_back(reg1);
    project.tracks.push_back(trk1);

    Track trk2;
    trk2.id = "trk_2";
    trk2.name = "Synth Lead";
    Region reg2;
    reg2.id = "reg_2";
    reg2.type = RegionType::Midi;
    reg2.startBeat = 0.0;
    reg2.lengthBeats = 4.0;
    reg2.midiNotes.push_back({"n2", 72, 0.0, 2.0, 0.9f});
    trk2.regions.push_back(reg2);
    project.tracks.push_back(trk2);

    OstinatiExportParams params;
    params.destinationFolder = tempDir;
    params.format = "wav";
    params.bitDepth = 16;

    ExportForOstinatiCommand cmd(params);
    REQUIRE(cmd.execute(project));

    OstinatiExportResult res = cmd.getLastResult();
    REQUIRE(res.success);

    juce::File bundleDir(res.exportDirectoryPath);
    REQUIRE(bundleDir.isDirectory());
    REQUIRE(bundleDir.getChildFile("MyMasterSong.wav").existsAsFile());
    REQUIRE(bundleDir.getChildFile("lyrics.json").existsAsFile());
    REQUIRE(bundleDir.getChildFile("song_card.json").existsAsFile());
    REQUIRE(bundleDir.getChildFile("SONG_CARD.md").existsAsFile());
    REQUIRE(bundleDir.getChildFile("stems").isDirectory());
    REQUIRE(bundleDir.getChildFile("MyMasterSong_Archive").isDirectory());

    juce::File(tempDir).deleteRecursively();
}
