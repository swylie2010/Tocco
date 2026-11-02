/*
==============================================================================
    test_f80_parity_release.cpp
    F80 — The Parity Release (`Q01`, `Q02`, `Q03`).
    Unit verification of:
      1. Stage 3 repairs (pairing token issuance only after desktop confirmation,
         `sound.set_controls` brightness/resonance application, and scratch import
         undo cleanup of copied project `audio/scratch_*.wav`);
      2. Stage 1 & 4 release candidate documentation, capability/exclusion matrix,
         asset provenance, lessons, and companion bundle completeness.
==============================================================================
*/
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "TestFixtures.h"
#include <remote/RemoteService.h>
#include <engine/AudioEngine.h>
#include <engine/LoopContentDetector.h>
#include <state/CommandVocabulary.h>
#include <state/ProjectPersistence.h>
#include <state/UndoStack.h>

#include <juce_audio_formats/juce_audio_formats.h>
#include <cmath>

using namespace MusiqueBox;

namespace {

struct ScopedTempDir {
    juce::File dir;
    explicit ScopedTempDir(const juce::String& prefix) {
        dir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                  .getChildFile(prefix + "_" + juce::Uuid().toString());
        dir.createDirectory();
    }
    ~ScopedTempDir() {
        dir.deleteRecursively();
    }
};

juce::File writeSineWavFile(const juce::File& file,
                            double durationSec = 1.0,
                            double sampleRate = 44100.0,
                            int numChannels = 1) {
    file.getParentDirectory().createDirectory();
    file.deleteFile();
    juce::WavAudioFormat wavFormat;
    std::unique_ptr<juce::FileOutputStream> outStream(file.createOutputStream());
    REQUIRE(outStream != nullptr);
    std::unique_ptr<juce::AudioFormatWriter> writer(
        wavFormat.createWriterFor(outStream.get(), sampleRate, static_cast<unsigned int>(numChannels), 16, {}, 0));
    REQUIRE(writer != nullptr);
    outStream.release();

    const int totalSamples = static_cast<int>( std::llround(durationSec * sampleRate));
    juce::AudioBuffer<float> buffer(numChannels, totalSamples);
    for (int ch = 0; ch < numChannels; ++ch) {
        float* dst = buffer.getWritePointer(ch);
        for (int i = 0; i < totalSamples; ++i) {
            const double t = static_cast<double>(i) / sampleRate;
            dst[i] = static_cast<float>(0.35 * std::sin(2.0 * juce::MathConstants<double>::pi * 220.0 * t));
        }
    }
    REQUIRE(writer->writeFromAudioSampleBuffer(buffer, 0, totalSamples));
    writer->flush();
    return file;
}

} // namespace

TEST_CASE("F80 Stage 3: Pairing token is withheld until desktop confirmation and sound.set_controls applies brightness/resonance",
          "[f80][remote][repair]") {
    ScopedTempDir temp("tocco_f80_repair");
    RemoteService remote(temp.dir.getChildFile("remote_store"));
    ProjectState project;
    project.projectId = "proj_f80_repair";
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    UndoStack undoStack;

    Track midiTrack;
    midiTrack.id = "trk_synth";
    midiTrack.name = "Lead Synth";
    midiTrack.type = TrackType::Midi;
    midiTrack.synthAttack = 0.02f;
    midiTrack.synthDecay = 0.25f;
    midiTrack.synthSustain = 0.6f;
    midiTrack.synthRelease = 0.30f;
    project.tracks.push_back(midiTrack);

    remote.setEnabled(true, &project, &engine);
    const auto inv = remote.createInvitation("F80 Studio Tablet", 60000);
    REQUIRE(inv["status"].toString() == "ok");

    // 1. requestPairing must NOT leak session_token while status == pending_confirmation
    const auto req = remote.requestPairing(
        inv["invitation_id"].toString().toStdString(),
        inv["pairing_code"].toString().toStdString(),
        inv["invitation_secret"].toString().toStdString(),
        "F80 Studio Tablet",
        "ios_safari");
    REQUIRE(req["status"].toString() == "pending_confirmation");
    const std::string sessionId = req["session_id"].toString().toStdString();
    REQUIRE(sessionId.rfind("sess_", 0) == 0);
    REQUIRE(!req.hasProperty("session_token"));

    // 2. confirmPairing issues the active session_token
    const auto confirmed = remote.confirmPairing(sessionId, true);
    REQUIRE(confirmed["status"].toString() == "ok");
    const std::string token = confirmed["session_token"].toString().toStdString();
    REQUIRE(token.rfind("tok_", 0) == 0);

    // 3. sound.set_controls applies brightness and resonance alongside attack and release
    juce::DynamicObject::Ptr cmd = new juce::DynamicObject();
    cmd->setProperty("session_token", juce::String(token));
    cmd->setProperty("sequence", static_cast<juce::int64>(1));
    cmd->setProperty("action", "sound.set_controls");
    cmd->setProperty("track_id", "trk_synth");
    cmd->setProperty("brightness", 0.80);
    cmd->setProperty("resonance", 0.45);
    cmd->setProperty("attack", 0.12);
    cmd->setProperty("release", 0.65);

    const auto res = remote.handleRemoteRequest(juce::var(cmd.get()), project, engine, undoStack);
    REQUIRE(res["status"].toString() == "ok");
    REQUIRE(res["code"].toString() == "sound_controls_updated");

    REQUIRE_THAT(project.tracks[0].synthAttack, Catch::Matchers::WithinAbs(0.12f, 1e-4f));
    REQUIRE_THAT(project.tracks[0].synthRelease, Catch::Matchers::WithinAbs(0.65f, 1e-4f));
    REQUIRE_THAT(project.tracks[0].synthDecay, Catch::Matchers::WithinAbs(0.05f + 0.80f * 1.95f, 1e-3f));
    REQUIRE_THAT(project.tracks[0].synthSustain, Catch::Matchers::WithinAbs(0.45f, 1e-4f));

    // Single Undo restores all 4 synth controls
    REQUIRE(undoStack.undo(project));
    REQUIRE_THAT(project.tracks[0].synthAttack, Catch::Matchers::WithinAbs(0.02f, 1e-4f));
    REQUIRE_THAT(project.tracks[0].synthDecay, Catch::Matchers::WithinAbs(0.25f, 1e-4f));
    REQUIRE_THAT(project.tracks[0].synthSustain, Catch::Matchers::WithinAbs(0.60f, 1e-4f));
    REQUIRE_THAT(project.tracks[0].synthRelease, Catch::Matchers::WithinAbs(0.30f, 1e-4f));
}

TEST_CASE("F80 Stage 3: ImportScratchCaptureCommand undo removes copied project audio file and redo restores it",
          "[f80][remote][scratch][repair]") {
    ScopedTempDir temp("tocco_f80_scratch_undo");
    RemoteService remote(temp.dir.getChildFile("remote_store"));

    const juce::File projDir = temp.dir.getChildFile("SongProject");
    projDir.createDirectory();
    const juce::File projFile = projDir.getChildFile("SongProject.tocco");

    ProjectState project;
    project.projectId = "proj_f80_scratch";
    project.projectFilePath = projFile.getFullPathName().toStdString();
    project.sandboxProjectRoot = projDir.getFullPathName().toStdString();

    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    UndoStack undoStack;

    const juce::File srcWav = writeSineWavFile(temp.dir.getChildFile("idea.wav"), 1.0, 44100.0, 1);
    const auto staged = remote.stageScratchCapture(
        srcWav, "Acoustic Hook", "Capo 2nd fret", "Field Recorder", "ios", "Try as chorus intro", false);
    REQUIRE(staged["status"].toString() == "ok");
    const std::string captureId = staged["capture_id"].toString().toStdString();
    const juce::File stagedWav = temp.dir.getChildFile("remote_store")
                                     .getChildFile("scratch")
                                     .getChildFile(juce::String(captureId) + ".wav");
    REQUIRE(stagedWav.existsAsFile());

    const juce::File copiedProjAudio = projDir.getChildFile("audio").getChildFile("scratch_" + juce::String(captureId) + ".wav");

    // 1. Direct ImportScratchCaptureCommand execute/undo removes the copied WAV from audio/ and keeps stagedWav intact
    ScratchCaptureItem item;
    REQUIRE(remote.getScratchCapture(captureId, item));
    ImportScratchCaptureCommand directCmd(item, "new", 4.0, true, &engine);
    REQUIRE(directCmd.execute(project));
    REQUIRE(project.tracks.size() == 1);
    REQUIRE(copiedProjAudio.existsAsFile());
    REQUIRE(directCmd.undo(project));
    REQUIRE(project.tracks.empty());
    REQUIRE(!copiedProjAudio.existsAsFile());
    REQUIRE(stagedWav.existsAsFile());

    // 2. UndoStack-wrapped importScratchCapture retains the audio file across SnapshotCommand undo/redo
    std::string importErr;
    REQUIRE(remote.importScratchCapture(captureId, "new", 4.0, true, project, engine, undoStack, importErr));
    REQUIRE(project.tracks.size() == 1);
    REQUIRE(project.tracks[0].regions.size() == 1);
    REQUIRE(copiedProjAudio.existsAsFile());

    REQUIRE(undoStack.undo(project));
    REQUIRE(project.tracks.empty());
    REQUIRE(stagedWav.existsAsFile());

    REQUIRE(undoStack.redo(project));
    REQUIRE(project.tracks.size() == 1);
    REQUIRE(copiedProjAudio.existsAsFile());
}

TEST_CASE("F80 Stage 4: Release documents name their limits and retain bundled content references",
          "[f80][release][manifest]") {
    const juce::File assetsDir = LoopContentDetector::assetsDirectory();
    REQUIRE(assetsDir.isDirectory());
    const juce::File repoRoot = assetsDir.getParentDirectory();

    const juce::File releaseNotesFile = repoRoot.getChildFile("developer").getChildFile("RELEASE-NOTES-0.1.0-mvp.md");
    const juce::File capabilitiesFile = repoRoot.getChildFile("developer").getChildFile("CAPABILITIES.md");
    const juce::File manualFile = repoRoot.getChildFile("MANUAL.md");
    const juce::File noticesFile = repoRoot.getChildFile("THIRD-PARTY-NOTICES.txt");
    const juce::File provenanceFile = assetsDir.getChildFile("PROVENANCE.json");

    REQUIRE(releaseNotesFile.existsAsFile());
    REQUIRE(capabilitiesFile.existsAsFile());
    REQUIRE(manualFile.existsAsFile());
    REQUIRE(noticesFile.existsAsFile());
    REQUIRE(provenanceFile.existsAsFile());

    const juce::String releaseNotes = releaseNotesFile.loadFileAsString();
    const juce::String capabilities = capabilitiesFile.loadFileAsString();

    // Presence of a score or an invented schema name cannot prove compatibility.
    // Keep actionable authoring links and honest limits in the public document.
    REQUIRE(releaseNotes.contains("255-track capacity"));
    REQUIRE(releaseNotes.contains("target was not met"));
    REQUIRE(releaseNotes.contains("plugin audio processing runs inside Tocco"));
    REQUIRE(releaseNotes.contains("style-packs/AUTHORING.md"));
    REQUIRE(releaseNotes.contains("assets/lessons/AUTHORING.md"));
    REQUIRE(repoRoot.getChildFile("developer/style-packs/AUTHORING.md").existsAsFile());
    REQUIRE_FALSE(releaseNotes.contains("tocco.style-pack.1"));
    REQUIRE_FALSE(releaseNotes.contains("tocco.lesson.1"));

    REQUIRE(capabilities.contains("80.90"));
    REQUIRE(capabilities.contains("C01-C46"));
    REQUIRE(capabilities.contains("E01-E06"));
    REQUIRE(capabilities.contains("T01-T06"));
    REQUIRE(capabilities.contains("Q01-Q03"));

    // Verify 16 bundled starter lessons + AUTHORING.md
    const juce::File lessonsDir = assetsDir.getChildFile("lessons");
    REQUIRE(lessonsDir.getChildFile("AUTHORING.md").existsAsFile());
    juce::Array<juce::File> lessonJsonFiles = lessonsDir.findChildFiles(juce::File::findFiles, false, "*.json");
    REQUIRE(lessonJsonFiles.size() >= 16);

    // Verify remote companion web assets
    const juce::File remoteDir = assetsDir.getChildFile("remote");
    REQUIRE(remoteDir.getChildFile("index.html").existsAsFile());
    REQUIRE(remoteDir.getChildFile("app.js").existsAsFile());
    REQUIRE(remoteDir.getChildFile("styles.css").existsAsFile());
    REQUIRE(remoteDir.getChildFile("manifest.json").existsAsFile());
}
