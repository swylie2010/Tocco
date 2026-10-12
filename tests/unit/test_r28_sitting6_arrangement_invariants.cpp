/*
    R28 sitting 6 arrangement proof.

    Resource cost: each audio case writes one temporary 22-second mono WAV
    (about 3.9 MiB) but renders only a few milliseconds. The cases add no
    threads, sleeps, model work, or network access. The before/after governed
    suite duration is recorded in the sitting notes rather than guessed here.
*/
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <agent/McpServer.h>
#include <engine/OfflineRenderService.h>
#include <shadow/ShadowState.h>
#include <shadow/ShadowStateBuffer.h>
#include <state/CommandVocabulary.h>
#include <state/ProjectPersistence.h>

#include "TestFixtures.h"
#include <cmath>
#include <limits>

using namespace MusiqueBox;
using Catch::Approx;

namespace {

struct TempArrangementSong {
    TempArrangementSong() {
        root = juce::File::getSpecialLocation(juce::File::tempDirectory)
            .getChildFile("ToccoTest_R28s6_" + juce::Uuid().toString());
        REQUIRE(root.createDirectory());
    }
    ~TempArrangementSong() { root.deleteRecursively(); }
    juce::File root;
};

juce::File writeConstantSong(const juce::File& root) {
    constexpr int samples = 44 * 22050; // 44 beats at 120 BPM, 44.1 kHz.
    juce::AudioBuffer<float> audio(1, samples);
    audio.clear();
    for (int i = 0; i < samples; ++i) audio.setSample(0, i, 0.1f);
    const auto file = root.getChildFile("constant.wav");
    juce::WavAudioFormat wav;
    auto stream = file.createOutputStream();
    auto writer = std::unique_ptr<juce::AudioFormatWriter>(
        wav.createWriterFor(stream.release(), 44100.0, 1, 32, {}, 0));
    REQUIRE(writer != nullptr);
    REQUIRE(writer->writeFromAudioSampleBuffer(audio, 0, samples));
    return file;
}

ProjectState counterexampleProject(const juce::File& root, const juce::File& audio) {
    ProjectState project;
    project.bpm = 120.0;
    project.projectFilePath = root.getChildFile("song.tocco").getFullPathName().toStdString();
    project.sandboxProjectRoot = root.getFullPathName().toStdString();
    project.sections.push_back({"section_1", "Verse", 8.0, 16.0});

    Track track;
    track.id = "music";
    track.name = "Music";
    track.type = TrackType::Audio;
    Region region;
    region.id = "long-audio";
    region.name = "Crossing region";
    region.type = RegionType::Audio;
    region.startBeat = 0.0;
    region.lengthBeats = 44.0;
    region.fileReference = audio.getFullPathName().toStdString();
    track.regions.push_back(region);
    track.automationLanes.push_back({"volume", {
        {"ap_inside", 10.0, -12.0f, "scurve"},
        {"ap_outside", 28.0, 0.0f, "linear"}}});
    track.automationLanes.push_back({"unrelated_control", {
        {"pan_before", 5.0, -0.25f, "linear"},
        {"pan_after", 60.0, 0.5f, "scurve"}}});
    project.tracks.push_back(track);

    project.masterAutomationLanes.push_back({"unused", {
        {"master_inside", 12.0, 0.2f, "linear"},
        {"master_outside", 30.0, 0.8f, "linear"}}});
    project.tempoMap.events = {
        {"te_inside", 16.0, 120.0, TempoCurveType::Step},
        {"te_outside", 28.0, 120.0, TempoCurveType::Step}};
    project.timeSignatureMap.events = {
        {"ts_inside", 20.0, 4, 4}, {"ts_outside", 30.0, 4, 4}};
    project.songAnalysis.detectedTempoEvents = {
        {"dte_inside", 14.0, 120.0, TempoCurveType::Step},
        {"dte_outside", 29.0, 120.0, TempoCurveType::Step}};
    project.songAnalysis.sectionMarkers = {
        {"marker_inside", "Verse", 0.0, 18.0},
        {"marker_outside", "Later", 0.0, 31.0}};
    project.songAnalysis.detectedChords = {
        {0.0, 22.0, "C", 1.0f, true}, {0.0, 32.0, "G", 1.0f, true}};
    return project;
}

OfflineRenderResult renderAt(const ProjectState& project, double beat) {
    OfflineRenderParams params;
    params.startBeat = beat;
    params.endBeat = beat + (512.0 / 44100.0) * 2.0;
    params.sampleRate = 44100;
    params.targetTrackOrBusId = "music";
    params.includeMasterChain = false;
    return OfflineRenderService::renderToBuffer(project, params);
}

} // namespace

TEST_CASE("R28 section move canonicalizes the audible counterexample and survives undo save open", "[r28][sitting6]") {
    TempArrangementSong song;
    const auto audio = writeConstantSong(song.root);
    auto project = counterexampleProject(song.root, audio);
    UndoStack undo;

    REQUIRE(undo.executeCommand(std::make_unique<MoveSectionCommand>("section_1", 40.0), project));
    const auto& points = project.tracks.front().automationLanes.front().points;
    REQUIRE(points.size() == 2);
    REQUIRE(points[0].id == "ap_outside");
    REQUIRE(points[0].beat == Approx(28.0));
    REQUIRE(points[1].id == "ap_inside");
    REQUIRE(points[1].beat == Approx(42.0));
    REQUIRE(points[1].curveShape == "scurve");
    const auto& unrelated = project.tracks.front().automationLanes[1].points;
    REQUIRE(unrelated[0].id == "pan_before");
    REQUIRE(unrelated[0].beat == Approx(5.0));
    REQUIRE(unrelated[0].value == Approx(-0.25f));
    REQUIRE(unrelated[1].id == "pan_after");
    REQUIRE(unrelated[1].beat == Approx(60.0));
    REQUIRE(unrelated[1].curveShape == "scurve");
    REQUIRE(project.tracks.front().regions.front().startBeat == Approx(0.0)); // crossing regions are not split/moved
    REQUIRE(project.masterAutomationLanes.front().points[0].id == "master_outside");
    REQUIRE(project.tempoMap.events[0].id == "te_outside");
    REQUIRE(project.timeSignatureMap.events[0].id == "ts_outside");
    REQUIRE(project.songAnalysis.detectedTempoEvents[0].id == "dte_outside");
    REQUIRE(project.songAnalysis.sectionMarkers[0].id == "marker_outside");
    REQUIRE(project.songAnalysis.detectedChords[0].chord == "G");

    // At beat 30 the canonical lane runs linearly from 0 dB at 28 to -12 dB
    // at 42: -12 * (2 / 14) = -12/7 dB. The old [42,28] order returned -12 dB.
    const double expectedDb = -12.0 / 7.0;
    // Audio-region playback is unity (the hidden 1.5x was removed 2026-09-28,
    // "playback is the file"); the oracle is the written 0.1 sample times the lane.
    const float expectedSample = 0.1f
        * juce::Decibels::decibelsToGain(static_cast<float>(expectedDb));
    const auto rendered = renderAt(project, 30.0);
    REQUIRE(rendered.success);
    REQUIRE(rendered.buffer.getSample(0, 0) == Approx(expectedSample).margin(2.0e-4f));

    REQUIRE(undo.undo(project));
    REQUIRE(project.tracks.front().automationLanes.front().points[0].beat == Approx(10.0));
    REQUIRE(undo.redo(project));
    REQUIRE(project.tracks.front().automationLanes.front().points[0].beat == Approx(28.0));

    const auto savedFile = song.root.getChildFile("reopened.tocco");
    const auto saved = saveProjectTransaction(project, savedFile, &undo, nullptr);
    INFO(saved.error);
    REQUIRE(saved.success);
    ProjectState reopened;
    LoadProjectCommand open(savedFile.getFullPathName().toStdString());
    REQUIRE(open.execute(reopened));
    INFO(open.getErrorMessage());
    REQUIRE(reopened.tracks.front().automationLanes.front().points[0].beat == Approx(28.0));
    const auto reopenedAudio = renderAt(reopened, 30.0);
    REQUIRE(reopenedAudio.success);
    REQUIRE(reopenedAudio.buffer.getSample(0, 0) == Approx(expectedSample).margin(2.0e-4f));
}

TEST_CASE("R28 group and delete transactions also leave the whole arrangement canonical", "[r28][sitting6]") {
    ProjectState project;
    project.sections.push_back({"section_1", "Verse", 8.0, 8.0});
    Track track;
    track.id = "music";
    Region first; first.id = "region_first"; first.startBeat = 8.0; first.lengthBeats = 2.0;
    Region second; second.id = "region_second"; second.startBeat = 10.0; second.lengthBeats = 2.0;
    track.regions = {first, second};
    track.automationLanes.push_back({"volume", {
        {"late", 30.0, 0.0f, "linear"}, {"early", 2.0, -6.0f, "linear"}}});
    project.tracks.push_back(std::move(track));

    BatchMoveRegionsCommand group({{"region_first", 5.0}});
    REQUIRE(group.execute(project));
    REQUIRE(project.tracks.front().regions[0].id == "region_second");
    REQUIRE(project.tracks.front().regions[1].id == "region_first");
    REQUIRE(project.tracks.front().automationLanes.front().points[0].id == "early");

    // Delete-without-contents still passes through the one post-edit owner.
    project.masterAutomationLanes.push_back({"volume", {
        {"master_late", 20.0, 0.0f, "linear"}, {"master_early", 1.0, -3.0f, "linear"}}});
    DeleteSectionCommand remove("section_1", false);
    REQUIRE(remove.execute(project));
    REQUIRE(project.masterAutomationLanes.front().points[0].id == "master_early");
    REQUIRE(project.masterAutomationLanes.front().points[1].id == "master_late");
}

TEST_CASE("R28 leftward moves and coincident events have one canonical last-wins policy", "[r28][sitting6]") {
    TempArrangementSong song;
    const auto audio = writeConstantSong(song.root);
    auto project = counterexampleProject(song.root, audio);
    project.sections.front() = {"section_1", "Bridge", 40.0, 16.0};
    project.tracks.front().automationLanes.front().points = {
        {"ap_a", 10.0, -3.0f, "linear"},
        {"ap_z", 42.0, -12.0f, "linear"},
        {"ap_m", 44.0, -6.0f, "linear"},
        {"ap_n", 50.0, 0.0f, "linear"}};
    project.masterAutomationLanes.front().points = {
        {"master_a", 10.0, 0.1f, "linear"}, {"master_z", 42.0, 0.9f, "linear"}};
    project.tempoMap.events = {
        {"te_a", 10.0, 100.0, TempoCurveType::Step},
        {"te_z", 42.0, 140.0, TempoCurveType::Step}};
    project.timeSignatureMap.events = {{"ts_a", 10.0, 3, 4}, {"ts_z", 42.0, 7, 8}};

    MoveSectionCommand move("section_1", 8.0);
    REQUIRE(move.execute(project));
    const auto& points = project.tracks.front().automationLanes.front().points;
    REQUIRE(points.size() == 4);
    REQUIRE(points[0].id == "ap_a");
    REQUIRE(points[0].beat == Approx(10.0));
    REQUIRE(points[1].id == "ap_z");
    REQUIRE(points[1].beat == Approx(10.0));
    REQUIRE(points[2].beat == Approx(12.0));
    REQUIRE(points[3].beat == Approx(18.0));
    REQUIRE(project.masterAutomationLanes.front().points[1].id == "master_z");
    REQUIRE(project.tempoMap.getBpmAtBeat(10.0) == Approx(140.0));
    const auto signature = project.timeSignatureMap.getTimeSignatureAtBeat(10.0);
    REQUIRE(signature.id == "ts_z");

    const auto rendered = renderAt(project, 10.0);
    REQUIRE(rendered.success);
    const float expected = 0.1f * juce::Decibels::decibelsToGain(-12.0f); // unity playback
    REQUIRE(rendered.buffer.getSample(0, 0) == Approx(expected).margin(2.0e-4f));

    const size_t beforeDuplicateCount = points.size();
    DuplicateSectionCommand duplicate("section_1", 24.0);
    REQUIRE(duplicate.execute(project));
    const auto& duplicatedPoints = project.tracks.front().automationLanes.front().points;
    REQUIRE(duplicatedPoints.size() > beforeDuplicateCount);
    for (size_t i = 1; i < duplicatedPoints.size(); ++i)
        REQUIRE(duplicatedPoints[i - 1].beat <= duplicatedPoints[i].beat);
    REQUIRE(std::any_of(duplicatedPoints.begin(), duplicatedPoints.end(), [](const AutomationPoint& point) {
        return point.id.starts_with("ap_") && point.id != "ap_a" && point.id != "ap_z"
            && point.id != "ap_m" && point.id != "ap_n";
    }));
}

TEST_CASE("R28 arrangement public doors reject non-finite values atomically", "[r28][sitting6]") {
    ProjectState project;
    project.sections.push_back({"section_1", "Verse", 8.0, 16.0});
    Track track;
    track.id = "music";
    Region region;
    region.id = "region_1";
    region.startBeat = 8.0;
    region.lengthBeats = 4.0;
    track.regions.push_back(region);
    project.tracks.push_back(track);
    const auto before = serializeProject(project, 0.0, false);
    const double nan = std::numeric_limits<double>::quiet_NaN();
    const double inf = std::numeric_limits<double>::infinity();

    MoveSectionCommand move("section_1", nan);
    REQUIRE_FALSE(move.execute(project));
    REQUIRE(serializeProject(project, 0.0, false) == before);
    ResizeSectionCommand resize("section_1", 8.0, inf);
    REQUIRE_FALSE(resize.execute(project));
    REQUIRE(serializeProject(project, 0.0, false) == before);
    AddSectionCommand add("Bad", nan, 4.0);
    REQUIRE_FALSE(add.execute(project));
    REQUIRE(serializeProject(project, 0.0, false) == before);
    DuplicateSectionCommand duplicate("section_1", inf);
    REQUIRE_FALSE(duplicate.execute(project));
    REQUIRE(serializeProject(project, 0.0, false) == before);
    BatchMoveRegionsCommand groupedMove({{"region_1", nan}});
    REQUIRE_FALSE(groupedMove.execute(project));
    REQUIRE(serializeProject(project, 0.0, false) == before);
    DuplicateRegionsCommand groupedDuplicate({"region_1"}, inf);
    REQUIRE_FALSE(groupedDuplicate.execute(project));
    REQUIRE(serializeProject(project, 0.0, false) == before);

    ProjectState invalid = project;
    invalid.sections.front().lengthBeats = -1.0;
    ProjectState destination = project;
    std::string error;
    REQUIRE_FALSE(deserializeProject(serializeProject(invalid, 0.0, false), destination, &error));
    REQUIRE(serializeProject(destination, 0.0, false) == before);
    REQUIRE(error.find("invalid span") != std::string::npos);
}

TEST_CASE("R28 MCP section move reaches the same canonical transaction", "[r28][sitting6][mcp]") {
    ProjectState project;
    project.sections.push_back({"section_1", "Verse", 8.0, 16.0});
    Track track;
    track.id = "music";
    track.automationLanes.push_back({"volume", {
        {"ap_inside", 10.0, -12.0f, "linear"}, {"ap_outside", 28.0, 0.0f, "linear"}}});
    project.tracks.push_back(track);
    auto engine = TestFixtures::makeEngine();
    UndoStack undo;
    ShadowStateBuffer shadow;
    McpServer server(project, *engine, undo, shadow, true);
    server.processLine(R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"move_section","arguments":{"section_id":"section_1","start_beat":40.0}}})");

    REQUIRE(project.sections.front().startBeat == Approx(40.0));
    REQUIRE(project.tracks.front().automationLanes.front().points[0].id == "ap_outside");
    REQUIRE(project.tracks.front().automationLanes.front().points[0].beat == Approx(28.0));
    REQUIRE(project.tracks.front().automationLanes.front().points[1].beat == Approx(42.0));
    REQUIRE(undo.undo(project));
    REQUIRE(project.tracks.front().automationLanes.front().points[0].id == "ap_inside");
}
