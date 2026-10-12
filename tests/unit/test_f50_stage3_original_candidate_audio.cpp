/*
==============================================================================
    F50 stage 3: a pitch option must sound higher; gain must sound quieter.
    Resource cost: four short OfflineRenderService renders, two small WAVs in
    an owned temp folder, independent WAV decode, and YIN on two sub-second
    excerpts. No GUI, plugin scan, service charge or live audio callback.
    Before/after suite duration is recorded in the stage notes.
==============================================================================
*/
#include <catch2/catch_test_macros.hpp>
#include "CollaborationTestHelpers.h"
#include <catch2/catch_approx.hpp>
#include <agent/CollaborationPreview.h>
#include <agent/FocusedMusicalContext.h>
#include <engine/PitchAnalyzer.h>
#include <engine/OfflineRenderService.h>
#include <state/UndoStack.h>
#include <state/ProjectVersions.h>
#include <ui/CollaborationPanel.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <thread>
using namespace MusiqueBox;

namespace {
constexpr int kRate = 44100;
ProjectState oneMelody() {
    ProjectState song; song.projectId = "f50_heard_song"; song.bpm = 120;
    Track melody; melody.id = "trk_melody"; melody.name = "Melody";
    melody.synthWaveShape = 0; melody.synthRelease = 0.01f;
    Region chorus; chorus.id = "chorus"; chorus.startBeat = 16; chorus.lengthBeats = 8;
    chorus.midiNotes.push_back({"note_1", 60, 2.0, 1.5});
    melody.regions.push_back(chorus); song.tracks.push_back(melody);
    song.selection.selectedRegionIds = {"chorus"};
    song.selection.selectedTrackIds = {"trk_melody"};
    return song;
}
juce::var noteOperation() {
    juce::var args(new juce::DynamicObject());
    args.getDynamicObject()->setProperty("note_id", "note_1");
    args.getDynamicObject()->setProperty("pitch", 64);
    args.getDynamicObject()->setProperty("start_beat", 2.0);
    args.getDynamicObject()->setProperty("length_beats", 1.5);
    args.getDynamicObject()->setProperty("velocity", 0.8);
    juce::var op(new juce::DynamicObject());
    op.getDynamicObject()->setProperty("command_name", "update_midi_note");
    op.getDynamicObject()->setProperty("arguments", args);
    juce::Array<juce::var> list; list.add(op); return list;
}
CollaborationProposal pitchProposal(const ProjectState& song) {
    CollaborationProposal p; p.id = "proposal_pitch"; p.projectId = song.projectId;
    p.sourceRevision = focusedSongRevision(song);
    p.selectionRevision = focusedSelectionRevision(song);
    p.startBeat = 16; p.endBeat = 24; p.operations = noteOperation();
    p.candidate = song; std::string error;
    REQUIRE(applyScopedProposalOperations(p.operations, p.candidate, 16, 24, false, error));
    return p;
}
juce::AudioBuffer<float> decoded(const std::string& path, int first, int count) {
    juce::AudioFormatManager formats; formats.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(juce::File(path)));
    REQUIRE(reader != nullptr);
    REQUIRE(reader->sampleRate == kRate);
    juce::AudioBuffer<float> buffer(1, count);
    REQUIRE(reader->read(&buffer, 0, count, first, true, false));
    return buffer;
}
double voicedHz(const std::string& path) {
    auto sound = decoded(path, static_cast<int>(1.10 * kRate), static_cast<int>(0.45 * kRate));
    auto profile = PitchAnalyzer::analyzeBuffer(sound, kRate, "chorus", "option");
    std::vector<double> voiced;
    for (const auto& frame : profile.frames)
        if (frame.f0Hz > 0 && frame.confidence >= 0.65f) voiced.push_back(frame.f0Hz);
    REQUIRE_FALSE(voiced.empty());
    std::sort(voiced.begin(), voiced.end());
    return voiced[voiced.size() / 2];
}
double centsFrom(double measured, double expected) {
    return std::abs(1200.0 * std::log2(measured / expected));
}
float greatestDifference(const juce::AudioBuffer<float>& a, const juce::AudioBuffer<float>& b) {
    REQUIRE(a.getNumSamples() == b.getNumSamples());
    float greatest = 0.0f;
    for (int i = 0; i < a.getNumSamples(); ++i)
        greatest = std::max(greatest, std::abs(a.getSample(0, i) - b.getSample(0, i)));
    return greatest;
}
bool waitForFinished(JobQueue& queue, const std::string& id, Job& job) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(35);
    while (std::chrono::steady_clock::now() < deadline) {
        if (queue.getJob(id, job) && job.status != JobStatus::Queued
            && job.status != JobStatus::Running) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return false;
}
juce::var invitedPitch(const ProjectState& song) {
    juce::var data(new juce::DynamicObject());
    data.getDynamicObject()->setProperty("author", "fixture collaborator");
    data.getDynamicObject()->setProperty("source_revision", juce::String(focusedSongRevision(song)));
    data.getDynamicObject()->setProperty("selection_revision", juce::String(focusedSelectionRevision(song)));
    data.getDynamicObject()->setProperty("concern", "Chorus does not lift");
    data.getDynamicObject()->setProperty("explanation", "Try E4 instead of C4");
    data.getDynamicObject()->setProperty("expected_effect", "Higher melodic peak");
    data.getDynamicObject()->setProperty("range_start_beat", 16.0);
    data.getDynamicObject()->setProperty("range_end_beat", 24.0);
    data.getDynamicObject()->setProperty("operations", noteOperation());
    return data;
}
}

TEST_CASE("F50 stage 3: C4 to E4 changes decoded sound only in the declared span", "[f50]") {
    auto song = oneMelody(); auto option = pitchProposal(song);
    const auto folder = juce::File::getSpecialLocation(juce::File::tempDirectory)
        .getChildFile("ToccoCollaborationPreviews").getChildFile(juce::Uuid().toString());
    const auto preview = renderCollaborationPreview(song, option, folder);
    INFO(preview.error); REQUIRE(preview.ok);
    REQUIRE(centsFrom(voicedHz(preview.originalFile), 261.6256) < 50.0);
    REQUIRE(centsFrom(voicedHz(preview.candidateFile), 329.6276) < 50.0);
    const auto beforeA = decoded(preview.originalFile, 0, static_cast<int>(0.9 * kRate));
    const auto beforeB = decoded(preview.candidateFile, 0, static_cast<int>(0.9 * kRate));
    REQUIRE(greatestDifference(beforeA, beforeB) <= 2.0f / 32768.0f);
    const auto afterA = decoded(preview.originalFile, static_cast<int>(2.2 * kRate), kRate);
    const auto afterB = decoded(preview.candidateFile, static_cast<int>(2.2 * kRate), kRate);
    REQUIRE(greatestDifference(afterA, afterB) <= 2.0f / 32768.0f);
    UndoStack history;
    REQUIRE(history.executeCommand(std::make_unique<AcceptCollaborationProposalCommand>(option), song));
    REQUIRE(history.undo(song));
    OfflineRenderParams params; params.startBeat = 16; params.endBeat = 24; params.sampleRate = kRate;
    const auto restored = OfflineRenderService::renderToBuffer(song, params);
    REQUIRE(restored.success);
    REQUIRE(restored.buffer.getNumSamples() == 4 * kRate);
    const auto original = decoded(preview.originalFile, 0, 4 * kRate);
    juce::AudioBuffer<float> restoredMono(1, 4 * kRate);
    restoredMono.copyFrom(0, 0, restored.buffer, 0, 0, 4 * kRate);
    REQUIRE(greatestDifference(original, restoredMono) <= 2.0f / 32768.0f);
    std::string cleanupError;
    REQUIRE(removeOwnedCollaborationPreview(juce::JSON::toString(preview.toVar(), true).toStdString(), cleanupError));
}

TEST_CASE("F50 stage 3: explicit track-wide minus six dB option measures quieter", "[f50]") {
    auto song = oneMelody(); auto option = pitchProposal(song);
    juce::var args(new juce::DynamicObject());
    args.getDynamicObject()->setProperty("track_id", "trk_melody");
    args.getDynamicObject()->setProperty("volume_db", -6.0);
    juce::var op(new juce::DynamicObject());
    op.getDynamicObject()->setProperty("command_name", "set_volume");
    op.getDynamicObject()->setProperty("arguments", args);
    juce::Array<juce::var> list; list.add(op);
    option.id = "proposal_gain"; option.operations = list; option.expandedScope = true;
    option.candidate = song; std::string error;
    REQUIRE(applyScopedProposalOperations(option.operations, option.candidate, 16, 24, true, error));
    const auto folder = juce::File::getSpecialLocation(juce::File::tempDirectory)
        .getChildFile("ToccoCollaborationPreviews").getChildFile(juce::Uuid().toString());
    const auto preview = renderCollaborationPreview(song, option, folder);
    INFO(preview.error); REQUIRE(preview.ok);
    REQUIRE_FALSE(preview.original.silent);
    REQUIRE(preview.candidate.rmsDbFS - preview.original.rmsDbFS == Catch::Approx(-6.0).margin(0.5));
    std::string cleanupError;
    REQUIRE(removeOwnedCollaborationPreview(juce::JSON::toString(preview.toVar(), true).toStdString(), cleanupError));
}

TEST_CASE("F50 stage 3: rendered option needs approval and F49 checkpoint before one Undoable Keep", "[f50]") {
    auto& workspace = CollaborationWorkspace::instance(); workspace.clearForTests();
    const auto folder = juce::File::getSpecialLocation(juce::File::tempDirectory)
        .getChildFile("ToccoTest_F50_" + juce::Uuid().toString());
    REQUIRE(folder.createDirectory());
    auto song = oneMelody();
    song.projectFilePath = folder.getChildFile("song.tocco").getFullPathName().toStdString();
    UndoStack history; JobQueue queue;
    const auto offered = workspace.submit(song, invitedPitch(song));
    REQUIRE(offered);
    const auto id = offered.data.getProperty("proposal_id", "").toString().toStdString();
    REQUIRE_FALSE(workspace.requestAcceptance(id, song, history, queue, true));
    REQUIRE(history.getUndoSize() == 0);
    const auto prepared = workspace.preparePreview(id, song, queue);
    REQUIRE(prepared);
    const auto previewId = prepared.data.getProperty("preview_job_id", "").toString().toStdString();
    Job previewJob;
    REQUIRE(waitForFinished(queue, previewId, previewJob));
    INFO(previewJob.error); REQUIRE(previewJob.status == JobStatus::Done);
    const auto preview = juce::JSON::parse(juce::String(previewJob.resultRef));
    REQUIRE(static_cast<bool>(preview.getProperty("ok", false)));
    REQUIRE(centsFrom(voicedHz(preview.getProperty("candidate_preview_ref", "").toString().toStdString()),
        329.6276) < 50.0);
    REQUIRE_FALSE(workspace.requestAcceptance(id, song, history, queue, false));
    REQUIRE(song.tracks[0].regions[0].midiNotes[0].pitch == 60);
    const auto checkpointRequest = workspace.requestAcceptance(id, song, history, queue, true);
    REQUIRE(checkpointRequest);
    const auto checkpointId = checkpointRequest.data.getProperty("checkpoint_job_id", "").toString().toStdString();
    REQUIRE_FALSE(checkpointId.empty());
    REQUIRE(history.getUndoSize() == 0);
    REQUIRE(song.tracks[0].regions[0].midiNotes[0].pitch == 60);
    Job checkpointJob;
    REQUIRE(waitForFinished(queue, checkpointId, checkpointJob));
    INFO(checkpointJob.error); REQUIRE(checkpointJob.status == JobStatus::Done);
    const auto kept = finishVerifiedKeep(workspace, id, song, history, queue);
    REQUIRE(kept);
    REQUIRE(kept.data.getProperty("status", "").toString() == "accepted");
    REQUIRE(song.tracks[0].regions[0].midiNotes[0].pitch == 64);
    REQUIRE(history.getUndoSize() == 1);
    REQUIRE(song.collaborationDecisions.size() == 1);
    const auto versionId = song.collaborationDecisions[0].checkpointVersionId;
    REQUIRE_FALSE(versionId.empty());
    REQUIRE(juce::File(versionStoreFolder(song).getChildFile("versions.json")).existsAsFile());
    REQUIRE_FALSE(song.collaborationDecisions[0].originalMeasurementsJson.empty());
    REQUIRE(history.undo(song));
    REQUIRE(song.tracks[0].regions[0].midiNotes[0].pitch == 60);
    REQUIRE(song.collaborationDecisions.empty());
    REQUIRE(history.redo(song));
    REQUIRE(song.tracks[0].regions[0].midiNotes[0].pitch == 64);
    std::string cleanupError;
    REQUIRE(removeOwnedCollaborationPreview(previewJob.resultRef, cleanupError));
    queue.shutdown(); workspace.clearForTests();
    REQUIRE(folder.deleteRecursively());
}

TEST_CASE("F50 stage 3: review controls have visible stable bounds at dialog size", "[f50][gui]") {
    auto song = oneMelody(); UndoStack history; JobQueue queue;
    CollaborationPanel panel(song, history, queue, nullptr);
    panel.setSize(620, 408);
    juce::Component* controls[] = {&panel.optionsCombo(), &panel.refreshButton(),
        &panel.prepareButton(), &panel.originalButton(), &panel.candidateButton(),
        &panel.stopButton(), &panel.keepButton(), &panel.rejectButton()};
    for (auto* control : controls) {
        REQUIRE(control->isVisible());
        REQUIRE(control->getWidth() >= 80);
        REQUIRE(control->getHeight() >= 30);
        REQUIRE(panel.getLocalBounds().contains(control->getBounds()));
    }
    REQUIRE(panel.originalButton().getBounds().getRight()
        <= panel.candidateButton().getBounds().getX());
    REQUIRE(panel.keepButton().getBounds().getRight()
        <= panel.rejectButton().getBounds().getX());
    queue.shutdown();
}
