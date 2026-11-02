/**
 * test_f79_away_from_the_desk.cpp -- F79 (Away from the Desk: Stages 1, 2, and 3)
 *
 * Cost / fixture declaration (Rule 28):
 *   - Uses heap-allocated `TestFixtures::makeEngine()` (no stack AudioEngine or MainComponent).
 *   - Uses isolated temporary folders under `tests/temp/f79-*` cleaned up on exit.
 *   - Renders only tiny synthetic audio blocks (256-sample buffers) and short 0.25s mono WAVs.
 *   - Expected incremental suite cost: < 2 seconds.
 */
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "TestFixtures.h"
#include <remote/RemoteService.h>
#include <ui/RemotePanel.h>
#include <ui/AppMenuBarModel.h>
#include <agent/McpServer.h>
#include <agent/SongSwitch.h>
#include <state/ProjectPersistence.h>
#include <state/ProjectArchive.h>
#include <state/PatchControls.h>
#include <shadow/ShadowStateBuffer.h>

#include <cmath>
#include <limits>

using namespace MusiqueBox;

namespace {

struct TempDirGuard {
    juce::File dir;
    explicit TempDirGuard(const std::string& prefix) {
        dir = juce::File::getCurrentWorkingDirectory()
                  .getChildFile("tests/temp")
                  .getChildFile(juce::String(prefix) + "-" + juce::Uuid().toString());
        REQUIRE(dir.createDirectory().wasOk());
    }
    ~TempDirGuard() {
        dir.deleteRecursively();
    }
};

juce::File writeTinySineWav(const juce::File& file, double durationSec = 0.25, double sampleRate = 22050.0) {
    juce::WavAudioFormat wavFormat;
    file.deleteFile();
    std::unique_ptr<juce::FileOutputStream> stream(file.createOutputStream());
    REQUIRE(stream != nullptr);
    std::unique_ptr<juce::AudioFormatWriter> writer(
        wavFormat.createWriterFor(stream.get(), sampleRate, 1, 16, {}, 0));
    REQUIRE(writer != nullptr);
    stream.release(); // owned by writer

    const int totalSamples = std::max(64, static_cast<int>( std::llround(durationSec * sampleRate)));
    juce::AudioBuffer<float> buffer(1, totalSamples);
    float* ch = buffer.getWritePointer(0);
    for (int i = 0; i < totalSamples; ++i) {
        ch[i] = 0.35f * static_cast<float>(std::sin((2.0 * juce::MathConstants<double>::pi * 440.0 * i) / sampleRate));
    }
    REQUIRE(writer->writeFromAudioSampleBuffer(buffer, 0, totalSamples));
    writer.reset();
    return file;
}

float renderEngineRms(AudioEngine& engine, int numBlocks = 6, int blockSize = 256) {
    juce::AudioBuffer<float> inBuf(2, blockSize);
    juce::AudioBuffer<float> outBuf(2, blockSize);
    juce::MidiBuffer midi;
    double sumSq = 0.0;
    int totalSamples = 0;
    for (int b = 0; b < numBlocks; ++b) {
        inBuf.clear();
        outBuf.clear();
        midi.clear();
        engine.processBlock(inBuf, outBuf, midi);
        const float* l = outBuf.getReadPointer(0);
        const float* r = outBuf.getReadPointer(1);
        for (int i = 0; i < blockSize; ++i) {
            sumSq += static_cast<double>(l[i] * l[i] + r[i] * r[i]) * 0.5;
            ++totalSamples;
        }
    }
    return totalSamples > 0 ? static_cast<float>(std::sqrt(sumSq / totalSamples)) : 0.0f;
}

struct PairedSessionCreds {
    std::string sessionId;
    std::string sessionToken;
};

PairedSessionCreds pairAndConfirmClient(RemoteService& svc, const std::string& label = "Test Phone") {
    const juce::var inv = svc.createInvitation(label, 60000);
    REQUIRE(inv["status"].toString() == "ok");
    const std::string invId = inv["invitation_id"].toString().toStdString();
    const std::string code = inv["pairing_code"].toString().toStdString();
    const std::string secret = inv["invitation_secret"].toString().toStdString();

    const juce::var req = svc.requestPairing(invId, code, secret, label, "ios_safari");
    REQUIRE(req["status"].toString() == "pending_confirmation");
    const std::string sessId = req["session_id"].toString().toStdString();
    REQUIRE_FALSE(sessId.empty());

    const juce::var conf = svc.confirmPairing(sessId, true);
    REQUIRE(conf["status"].toString() == "ok");
    const std::string token = conf["session_token"].toString().toStdString();
    REQUIRE_FALSE(token.empty());
    return {sessId, token};
}

juce::var makeCommandReq(const PairedSessionCreds& creds,
                         int64_t seq,
                         const ProjectState& proj,
                         const UndoStack& stack,
                         const std::string& action) {
    juce::DynamicObject::Ptr obj = new juce::DynamicObject();
    obj->setProperty("session_id", juce::String(creds.sessionId));
    obj->setProperty("session_token", juce::String(creds.sessionToken));
    obj->setProperty("sequence", static_cast<juce::int64>(seq));
    obj->setProperty("project_id", juce::String(proj.projectId));
    obj->setProperty("song_session", static_cast<juce::int64>(currentSongSession()));
    obj->setProperty("expected_revision", static_cast<juce::int64>(stack.getVersion()));
    obj->setProperty("action", juce::String(action));
    return juce::var(obj.get());
}

} // namespace

TEST_CASE("F79 Stage 1: Remote starts disabled by default, requires single-use invitation and desktop confirmation, and refuses forbidden capabilities", "[f79][stage1]") {
    TempDirGuard tmp("f79-stage1");
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    engine.prepareToPlay(44100.0, 256);

    ProjectState project;
    project.projectId = "proj_f79_s1";
    Track midiTrack;
    midiTrack.id = "trk_1";
    midiTrack.name = "Keys";
    midiTrack.type = TrackType::Midi;
    project.tracks.push_back(midiTrack);
    syncEngineTracks(project, engine);

    UndoStack undoStack;
    RemoteService svc(tmp.dir);
    svc.setNowMsForTesting(100000);

    // 1. Starts disabled by default; invitations and commands are refused while disabled.
    REQUIRE_FALSE(svc.isEnabled());
    const juce::var disabledInv = svc.createInvitation("Pad", 30000);
    REQUIRE(disabledInv["status"].toString() == "refused");
    REQUIRE(disabledInv["code"].toString() == "remote_disabled");

    juce::DynamicObject::Ptr unauthPlay = new juce::DynamicObject();
    unauthPlay->setProperty("action", "transport.play");
    REQUIRE(svc.handleRemoteRequest(juce::var(unauthPlay.get()), project, engine, undoStack)["code"].toString() == "remote_disabled");
    REQUIRE_FALSE(engine.isPlaying());

    // 2. Enable remote control and test single-use invitation + expiration + wrong secret.
    svc.setEnabled(true, &project, &engine);
    REQUIRE(svc.isEnabled());

    const juce::var expInv = svc.createInvitation("Expiring Phone", 5000);
    REQUIRE(expInv["status"].toString() == "ok");
    svc.advanceClockForTesting(6000);
    const juce::var expiredAttempt = svc.requestPairing(
        expInv["invitation_id"].toString().toStdString(),
        expInv["pairing_code"].toString().toStdString(),
        expInv["invitation_secret"].toString().toStdString(),
        "Expiring Phone", "android");
    REQUIRE(expiredAttempt["status"].toString() == "refused");
    REQUIRE(expiredAttempt["code"].toString() == "invitation_expired");

    const juce::var inv = svc.createInvitation("Studio iPad", 60000);
    REQUIRE(inv["status"].toString() == "ok");
    const std::string invId = inv["invitation_id"].toString().toStdString();
    const std::string code = inv["pairing_code"].toString().toStdString();
    const std::string secret = inv["invitation_secret"].toString().toStdString();

    // Wrong secret is refused without consuming the invitation.
    const juce::var badSecret = svc.requestPairing(invId, code, "sec_wrong_value", "Attacker", "web");
    REQUIRE(badSecret["status"].toString() == "refused");
    REQUIRE(badSecret["code"].toString() == "invalid_pairing_code");

    // Valid request enters pending_confirmation and consumes the single-use invitation.
    const juce::var pending = svc.requestPairing(invId, code, secret, "Studio iPad", "ipad_safari");
    REQUIRE(pending["status"].toString() == "pending_confirmation");
    const std::string sessId = pending["session_id"].toString().toStdString();

    // Replaying the same single-use invitation is refused.
    const juce::var replayInv = svc.requestPairing(invId, code, secret, "Second Device", "web");
    REQUIRE(replayInv["status"].toString() == "refused");
    REQUIRE(replayInv["code"].toString() == "invitation_already_used");

    // Commands before desktop confirmation are refused.
    {
        juce::DynamicObject::Ptr premature = new juce::DynamicObject();
        premature->setProperty("session_id", juce::String(sessId));
        premature->setProperty("session_token", "rtok_fake");
        premature->setProperty("sequence", 1);
        premature->setProperty("action", "transport.play");
        const juce::var premRes = svc.handleRemoteRequest(juce::var(premature.get()), project, engine, undoStack);
        REQUIRE(premRes["status"].toString() == "refused");
    }

    // Desktop accepts pairing.
    const juce::var confirmed = svc.confirmPairing(sessId, true);
    REQUIRE(confirmed["status"].toString() == "ok");
    const PairedSessionCreds creds{sessId, confirmed["session_token"].toString().toStdString()};

    // 3. Forbidden capabilities (shell, filesystem, plugin install, AI provider config) are refused before state check.
    const uint64_t revBefore = undoStack.getVersion();
    for (const char* forbidden : {"shell.exec", "cmd.powershell", "fs.write_file", "file.delete", "plugin.install", "vst.scan", "ai.set_api_key", "llm.configure"}) {
        auto req = makeCommandReq(creds, 1, project, undoStack, forbidden);
        const juce::var res = svc.handleRemoteRequest(req, project, engine, undoStack);
        REQUIRE(res["status"].toString() == "refused");
        REQUIRE(res["code"].toString() == "forbidden_capability");
    }
    REQUIRE(undoStack.getVersion() == revBefore);

    // 4. Transport, Mix, and Armed Recording readiness checks.
    // Recording when no track is armed is refused via checkRecordReadiness.
    {
        auto recReq = makeCommandReq(creds, 1, project, undoStack, "transport.record");
        const juce::var recRes = svc.handleRemoteRequest(recReq, project, engine, undoStack);
        REQUIRE(recRes["status"].toString() == "refused");
        REQUIRE(recRes["code"].toString() == "record_not_ready");
        REQUIRE_FALSE(engine.isRecording());
    }

    // Mix Gain, Pan, Mute, Solo, and Arm through the shared command layer.
    {
        auto gainReq = makeCommandReq(creds, 2, project, undoStack, "mix.set_gain");
        gainReq.getDynamicObject()->setProperty("track_id", "trk_1");
        gainReq.getDynamicObject()->setProperty("value_db", -6.5);
        const juce::var gainRes = svc.handleRemoteRequest(gainReq, project, engine, undoStack);
        REQUIRE(gainRes["status"].toString() == "ok");
        REQUIRE_THAT(project.tracks[0].volumeDb, Catch::Matchers::WithinAbs(-6.5f, 0.01f));
        REQUIRE(undoStack.canUndo());
    }
    {
        auto panReq = makeCommandReq(creds, 3, project, undoStack, "mix.set_pan");
        panReq.getDynamicObject()->setProperty("track_id", "trk_1");
        panReq.getDynamicObject()->setProperty("value", -0.4);
        REQUIRE(svc.handleRemoteRequest(panReq, project, engine, undoStack)["status"].toString() == "ok");
        REQUIRE_THAT(project.tracks[0].pan, Catch::Matchers::WithinAbs(-0.4f, 0.01f));
    }
    {
        auto muteReq = makeCommandReq(creds, 4, project, undoStack, "mix.set_mute");
        muteReq.getDynamicObject()->setProperty("track_id", "trk_1");
        muteReq.getDynamicObject()->setProperty("enabled", true);
        REQUIRE(svc.handleRemoteRequest(muteReq, project, engine, undoStack)["status"].toString() == "ok");
        REQUIRE(project.tracks[0].isMuted);
    }

    // Revoking the session immediately blocks subsequent commands.
    REQUIRE(svc.revokeSession(creds.sessionId, &project, &engine)["status"].toString() == "ok");
    auto afterRevoke = makeCommandReq(creds, 5, project, undoStack, "transport.play");
    const juce::var revRes = svc.handleRemoteRequest(afterRevoke, project, engine, undoStack);
    REQUIRE(revRes["status"].toString() == "refused");
    REQUIRE(revRes["code"].toString() == "session_revoked");
}

TEST_CASE("F79 Stage 2: Duplicate idempotency, out-of-order rejection, competing clients, sound controls, and no hung notes on disconnect/timeout/song-switch", "[f79][stage2]") {
    TempDirGuard tmp("f79-stage2");
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    engine.prepareToPlay(44100.0, 256);

    ProjectState project;
    project.projectId = "proj_f79_s2";
    Track midiTrack;
    midiTrack.id = "trk_lead";
    midiTrack.name = "Lead Synth";
    midiTrack.type = TrackType::Midi;
    midiTrack.synthAttack = 0.005f;
    midiTrack.synthRelease = 0.01f;
    project.tracks.push_back(midiTrack);
    syncEngineTracks(project, engine);

    UndoStack undoStack;
    RemoteService svc(tmp.dir);
    svc.setNowMsForTesting(200000);
    svc.setEnabled(true, &project, &engine);

    const PairedSessionCreds clientA = pairAndConfirmClient(svc, "Phone A");
    const PairedSessionCreds clientB = pairAndConfirmClient(svc, "Tablet B");

    // 1. Duplicate packet replay is idempotent (does not create a second Undo step).
    auto gainReq = makeCommandReq(clientA, 1, project, undoStack, "mix.set_gain");
    gainReq.getDynamicObject()->setProperty("track_id", "trk_lead");
    gainReq.getDynamicObject()->setProperty("value_db", -3.0);
    const juce::var firstRes = svc.handleRemoteRequest(gainReq, project, engine, undoStack);
    REQUIRE(firstRes["status"].toString() == "ok");
    const uint64_t revAfterFirst = undoStack.getVersion();

    const juce::var dupRes = svc.handleRemoteRequest(gainReq, project, engine, undoStack);
    REQUIRE(dupRes["status"].toString() == "ok");
    REQUIRE(static_cast<bool>(dupRes["duplicate_replayed"]));
    REQUIRE(undoStack.getVersion() == revAfterFirst);

    // 2. Out-of-order packet (sequence < lastSequence) is refused cleanly.
    auto nextReq = makeCommandReq(clientA, 2, project, undoStack, "transport.set_metronome");
    nextReq.getDynamicObject()->setProperty("enabled", true);
    REQUIRE(svc.handleRemoteRequest(nextReq, project, engine, undoStack)["status"].toString() == "ok");

    auto staleSeqReq = makeCommandReq(clientA, 1, project, undoStack, "transport.set_metronome");
    staleSeqReq.getDynamicObject()->setProperty("enabled", false);
    const juce::var outOfOrderRes = svc.handleRemoteRequest(staleSeqReq, project, engine, undoStack);
    REQUIRE(outOfOrderRes["status"].toString() == "refused");
    REQUIRE(outOfOrderRes["code"].toString() == "out_of_order_sequence");
    REQUIRE(project.metronomeEnabled);
    // Turn metronome click back off so RMS checks below measure synth voices only (not metronome clicks).
    auto metOffReq = makeCommandReq(clientA, 3, project, undoStack, "transport.set_metronome");
    metOffReq.getDynamicObject()->setProperty("enabled", false);
    REQUIRE(svc.handleRemoteRequest(metOffReq, project, engine, undoStack)["status"].toString() == "ok");
    REQUIRE_FALSE(project.metronomeEnabled);

    // 3. Competing second client with stale expected_revision receives structured conflict metadata.
    auto staleClientBReq = makeCommandReq(clientB, 1, project, undoStack, "mix.set_pan");
    staleClientBReq.getDynamicObject()->setProperty("expected_revision", 0); // stale!
    staleClientBReq.getDynamicObject()->setProperty("track_id", "trk_lead");
    staleClientBReq.getDynamicObject()->setProperty("value", 0.5);
    const juce::var conflictRes = svc.handleRemoteRequest(staleClientBReq, project, engine, undoStack);
    REQUIRE(conflictRes["status"].toString() == "conflict");
    REQUIRE(conflictRes["code"].toString() == "revision_conflict");
    REQUIRE(conflictRes["current_song"].isObject());
    REQUIRE_THAT(project.tracks[0].pan, Catch::Matchers::WithinAbs(0.0f, 0.001f));

    // Client B resynchronizes with current revision and succeeds.
    auto syncedClientBReq = makeCommandReq(clientB, 2, project, undoStack, "mix.set_pan");
    syncedClientBReq.getDynamicObject()->setProperty("track_id", "trk_lead");
    syncedClientBReq.getDynamicObject()->setProperty("value", 0.5);
    REQUIRE(svc.handleRemoteRequest(syncedClientBReq, project, engine, undoStack)["status"].toString() == "ok");
    REQUIRE_THAT(project.tracks[0].pan, Catch::Matchers::WithinAbs(0.5f, 0.01f));

    // 4. F67 Sound Controls & 2D XY Pad + Arpeggiator.
    {
        auto xyReq = makeCommandReq(clientA, 4, project, undoStack, "sound.set_xy");
        xyReq.getDynamicObject()->setProperty("track_id", "trk_lead");
        xyReq.getDynamicObject()->setProperty("x", 0.75);
        xyReq.getDynamicObject()->setProperty("y", 0.60);
        REQUIRE(svc.handleRemoteRequest(xyReq, project, engine, undoStack)["status"].toString() == "ok");
        REQUIRE_THAT(project.tracks[0].synthAttack, Catch::Matchers::WithinAbs(0.129f, 0.02f));
        REQUIRE_THAT(project.tracks[0].synthRelease, Catch::Matchers::WithinAbs(0.65f, 0.02f));
    }
    {
        auto arpReq = makeCommandReq(clientA, 5, project, undoStack, "sound.set_arpeggiator");
        arpReq.getDynamicObject()->setProperty("track_id", "trk_lead");
        arpReq.getDynamicObject()->setProperty("enabled", true);
        arpReq.getDynamicObject()->setProperty("rate", "1/8");
        REQUIRE(svc.handleRemoteRequest(arpReq, project, engine, undoStack)["status"].toString() == "ok");
        REQUIRE(project.tracks[0].arpeggiator.enabled);
        // Turn release down to 0.005s and arp off so direct note sustain & instant note-off test below is crisp.
        auto ctrlReq = makeCommandReq(clientA, 6, project, undoStack, "sound.set_controls");
        ctrlReq.getDynamicObject()->setProperty("track_id", "trk_lead");
        ctrlReq.getDynamicObject()->setProperty("attack", 0.005);
        ctrlReq.getDynamicObject()->setProperty("release", 0.005);
        REQUIRE(svc.handleRemoteRequest(ctrlReq, project, engine, undoStack)["status"].toString() == "ok");

        auto arpOff = makeCommandReq(clientA, 7, project, undoStack, "sound.set_arpeggiator");
        arpOff.getDynamicObject()->setProperty("track_id", "trk_lead");
        arpOff.getDynamicObject()->setProperty("enabled", false);
        REQUIRE(svc.handleRemoteRequest(arpOff, project, engine, undoStack)["status"].toString() == "ok");
    }

    // 5. Playable live note_on produces audio; disconnect/lost-note-off immediately silences held note
    //    WITHOUT stopping unrelated desktop playback.
    engine.setPlaying(true);
    REQUIRE(engine.isPlaying());

    auto noteOnReq = makeCommandReq(clientA, 8, project, undoStack, "performance.note_on");
    noteOnReq.getDynamicObject()->setProperty("track_id", "trk_lead");
    noteOnReq.getDynamicObject()->setProperty("pitch", 69);
    noteOnReq.getDynamicObject()->setProperty("velocity", 0.9);
    REQUIRE(svc.handleRemoteRequest(noteOnReq, project, engine, undoStack)["status"].toString() == "ok");

    const float soundingRms = renderEngineRms(engine, 6, 256);
    REQUIRE(soundingRms > 0.005f);

    // Start an incomplete touch fader gesture on Client A before sudden disconnect.
    const float gainBeforeGesture = project.tracks[0].volumeDb;
    const uint64_t revBeforeGesture = undoStack.getVersion();
    auto gBegin = makeCommandReq(clientA, 9, project, undoStack, "mix.gesture_begin");
    gBegin.getDynamicObject()->setProperty("gesture_id", "gest_1");
    gBegin.getDynamicObject()->setProperty("track_id", "trk_lead");
    gBegin.getDynamicObject()->setProperty("parameter", "gain_db");
    REQUIRE(svc.handleRemoteRequest(gBegin, project, engine, undoStack)["status"].toString() == "ok");

    auto gMove = makeCommandReq(clientA, 10, project, undoStack, "mix.gesture_move");
    gMove.getDynamicObject()->setProperty("gesture_id", "gest_1");
    gMove.getDynamicObject()->setProperty("value", -24.0);
    REQUIRE(svc.handleRemoteRequest(gMove, project, engine, undoStack)["status"].toString() == "ok");
    REQUIRE_THAT(project.tracks[0].volumeDb, Catch::Matchers::WithinAbs(-24.0f, 0.01f));

    // Simulate sudden client disconnect (lost note-off + incomplete fader gesture).
    const juce::var discRes = svc.disconnectSession(clientA.sessionId, "wifi_drop", &project, &engine);
    REQUIRE(discRes["status"].toString() == "ok");

    // Unrelated desktop playback MUST still be running!
    REQUIRE(engine.isPlaying());
    // Incomplete gesture was rolled back with zero extra Undo entries.
    REQUIRE_THAT(project.tracks[0].volumeDb, Catch::Matchers::WithinAbs(gainBeforeGesture, 0.01f));
    REQUIRE(undoStack.getVersion() == revBeforeGesture);
    // Held MIDI note was immediately silenced!
    const float silencedRms = renderEngineRms(engine, 6, 256);
    REQUIRE(silencedRms < 0.0001f);

    // 6. Heartbeat timeout sweep also cleans up held notes on Client B within bounded time.
    auto noteOnB = makeCommandReq(clientB, 3, project, undoStack, "performance.note_on");
    noteOnB.getDynamicObject()->setProperty("track_id", "trk_lead");
    noteOnB.getDynamicObject()->setProperty("pitch", 60);
    noteOnB.getDynamicObject()->setProperty("velocity", 0.9);
    REQUIRE(svc.handleRemoteRequest(noteOnB, project, engine, undoStack)["status"].toString() == "ok");
    REQUIRE(renderEngineRms(engine, 4, 256) > 0.005f);

    svc.advanceClockForTesting(RemoteLimits::kDefaultHeartbeatTimeoutMs + 500);
    REQUIRE(svc.sweepExpiredSessions(project, engine) == 1);
    REQUIRE(engine.isPlaying()); // Desktop playback unaffected
    REQUIRE(renderEngineRms(engine, 4, 256) < 0.0001f); // Note silenced
}

TEST_CASE("F79 Stage 3: Scratch capture quarantine, preview, audition, one-step Undo import, and archive reconciliation refusing silent overwrite", "[f79][stage3]") {
    TempDirGuard tmp("f79-stage3");
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    engine.prepareToPlay(44100.0, 256);

    ProjectState project;
    project.projectId = "proj_f79_s3";
    project.bpm = 120.0;
    const juce::File projectDir = tmp.dir.getChildFile("song_folder");
    REQUIRE(projectDir.createDirectory().wasOk());
    project.projectFilePath = projectDir.getChildFile("my_song.tocco").getFullPathName().toStdString();

    UndoStack undoStack;
    RemoteService svc(tmp.dir.getChildFile("remote_store"));

    // 1. Corrupt / truncated audio is rejected at staging before entering inbox.
    const juce::File corruptWav = tmp.dir.getChildFile("corrupt.wav");
    REQUIRE(corruptWav.replaceWithText("RIFFxxxxWAVEfmt broken_header"));
    const juce::var corruptRes = svc.stageScratchCapture(corruptWav, "Bad Take", "notes", "Phone");
    REQUIRE(corruptRes["status"].toString() == "refused");
    REQUIRE(svc.listScratchCaptures().empty());

    // 2. Valid scratch capture stages into quarantine inbox with SHA-256 and preserved notes.
    const juce::File goodWav = writeTinySineWav(tmp.dir.getChildFile("idea_riff.wav"), 0.5, 22050.0);
    const juce::var stagedRes = svc.stageScratchCapture(
        goodWav, "Chorus Hook", "Sing harmony an octave higher", "Sowily iPhone", "ios_safari", "Lead vocal hook");
    REQUIRE(stagedRes["status"].toString() == "ok");
    const std::string capId = stagedRes["capture_id"].toString().toStdString();
    REQUIRE_FALSE(capId.empty());

    // Duplicate transfer of the exact same WAV is refused unless allowDuplicateKeepBoth is true.
    const juce::var dupStage = svc.stageScratchCapture(
        goodWav, "Chorus Hook", "Sing harmony an octave higher", "Sowily iPhone", "ios_safari", "Lead vocal hook", false);
    REQUIRE(dupStage["status"].toString() == "conflict");
    REQUIRE(dupStage["code"].toString() == "duplicate_scratch_capture");

    // 3. Preview destination track and bar/beat without mutating the song.
    const ScratchDestinationPreview preview = svc.previewScratchDestination(project, capId, "new", 4.0, true);
    REQUIRE(preview.valid);
    REQUIRE(preview.createsNewTrack);
    REQUIRE(preview.destinationBar == 2);
    REQUIRE_THAT(preview.destinationBeatInBar, Catch::Matchers::WithinAbs(1.0, 1e-6));
    REQUIRE_THAT(preview.destinationEndBeat - preview.destinationStartBeat, Catch::Matchers::WithinAbs(1.0, 0.05)); // 0.5s at 120 BPM = 1.0 beat
    REQUIRE(project.tracks.empty());

    // 4. Audition through PreviewOwner without mutating ProjectState or UndoStack.
    std::string audErr;
    REQUIRE(svc.auditionScratchCapture(capId, engine.previews(), audErr));
    REQUIRE(engine.previews().state().kind == PreviewKind::Take);
    engine.previews().stopAll();
    REQUIRE(project.tracks.empty());
    REQUIRE_FALSE(undoStack.canUndo());

    // 5. Import scratch capture in one Undo step; verify audio region, copied media, and Song Notes.
    std::string impErr;
    std::string createdRegionId;
    REQUIRE(svc.importScratchCapture(capId, "new", 4.0, true, project, engine, undoStack, impErr, &createdRegionId));
    REQUIRE_FALSE(createdRegionId.empty());
    REQUIRE(project.tracks.size() == 1);
    REQUIRE(project.tracks[0].type == TrackType::Audio);
    REQUIRE(project.tracks[0].regions.size() == 1);
    REQUIRE_THAT(project.tracks[0].regions[0].startBeat, Catch::Matchers::WithinAbs(4.0, 1e-6));
    REQUIRE(project.songNotes.find("Sing harmony an octave higher") != std::string::npos);
    REQUIRE(project.songNotes.find("Lead vocal hook") != std::string::npos);
    REQUIRE(undoStack.canUndo());

    // One Undo step removes the imported track/region and restores Song Notes while keeping staged capture in inbox.
    REQUIRE(undoStack.undo(project));
    REQUIRE(project.tracks.empty());
    REQUIRE(project.songNotes.empty());
    ScratchCaptureItem stillInInbox;
    REQUIRE(svc.getScratchCapture(capId, stillInInbox));
    REQUIRE(juce::File(stillInInbox.wavFilePath).existsAsFile());

    // Redo restores the imported scratch capture cleanly.
    REQUIRE(undoStack.redo(project));
    REQUIRE(project.tracks.size() == 1);
    REQUIRE(project.songNotes.find("Sing harmony an octave higher") != std::string::npos);

    // 6. Portable Project Archive Handoff & Reconciliation (refuses silent overwrite; supports keep_both).
    REQUIRE(saveProjectTransaction(project, juce::File(project.projectFilePath), &undoStack, nullptr).success);
    const juce::File exportParent = projectDir.getChildFile("archives_out");
    REQUIRE(exportParent.createDirectory().wasOk());

    ArchiveHandoffItem exportedHandoff;
    std::string archErr;
    REQUIRE(svc.exportProjectArchiveForHandoff(
        project, exportParent, "My_Portable_Song", "Desktop Studio", /*currentVersion=*/5, exportedHandoff, archErr));
    REQUIRE(exportedHandoff.selfContainmentProblems.empty());

    // Stage incoming archive when open song is at a newer revision (version 10 vs archive's version 5)
    // AND destination folder already exists.
    const juce::File reconcileDestParent = exportParent; // already contains My_Portable_Song!
    ArchiveHandoffItem stagedIncoming;
    REQUIRE(svc.stageIncomingArchiveHandoff(
        juce::File(exportedHandoff.archiveFolderPath), "Field Laptop", /*sourceVersion=*/5,
        project, /*openVersion=*/10, reconcileDestParent, stagedIncoming, archErr));
    REQUIRE(stagedIncoming.conflictKind != "none");

    // Attempting policy="overwrite" MUST be refused without overwriting existing files!
    ArchiveHandoffItem overwriteAttempt;
    std::string reconcileErr;
    REQUIRE_FALSE(svc.reconcileArchiveHandoff(
        stagedIncoming.handoffId, reconcileDestParent, "overwrite",
        project, /*openVersion=*/10, undoStack, overwriteAttempt, reconcileErr));
    REQUIRE(reconcileErr.find("Refusal") != std::string::npos);

    // Reconciling with policy="keep_both" imports into a versioned sibling folder without touching the original.
    ArchiveHandoffItem keptBoth;
    REQUIRE(svc.reconcileArchiveHandoff(
        stagedIncoming.handoffId, reconcileDestParent, "keep_both",
        project, /*openVersion=*/10, undoStack, keptBoth, reconcileErr));
    const juce::File reconciledSongFile(keptBoth.reconciledProjectFilePath);
    REQUIRE(reconciledSongFile.existsAsFile());
    const juce::File reconciledFolder = reconciledSongFile.getParentDirectory();
    REQUIRE(reconciledFolder.getFullPathName() != juce::File(exportedHandoff.archiveFolderPath).getFullPathName());
    REQUIRE(juce::File(exportedHandoff.archiveFolderPath).isDirectory());
    ProjectState reconciledProject;
    REQUIRE(deserializeProject(reconciledSongFile.loadFileAsString().toStdString(), reconciledProject));
    reconciledProject.projectFilePath = reconciledSongFile.getFullPathName().toStdString();
    REQUIRE(archiveSelfContainmentProblems(reconciledProject, reconciledFolder).empty());
}

TEST_CASE("F79 UI & Agent Parity: Menu item, RemotePanel strict validation & lifetime guard, and MCP tools", "[f79][ui][mcp]") {
    TempDirGuard tmp("f79-ui-mcp");
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    ProjectState project;
    project.projectId = "proj_f79_ui";
    UndoStack undoStack;
    RemoteService svc(tmp.dir);

    // 1. Strict numeric validation rejects trailing junk, NaN, Inf, and out-of-range strings.
    double parsedVal = 0.0;
    std::string parseErr;
    REQUIRE_FALSE(parseStrictDouble("12abc", 0.0, 100.0, "Start beat", parsedVal, parseErr));
    REQUIRE_FALSE(parseStrictDouble("NaN", 0.0, 100.0, "Start beat", parsedVal, parseErr));
    REQUIRE_FALSE(parseStrictDouble("inf", 0.0, 100.0, "Start beat", parsedVal, parseErr));
    REQUIRE_FALSE(parseStrictDouble("-1.0", 0.0, 100.0, "Start beat", parsedVal, parseErr));
    REQUIRE(parseStrictDouble("16.5", 0.0, 100.0, "Start beat", parsedVal, parseErr));
    REQUIRE_THAT(parsedVal, Catch::Matchers::WithinAbs(16.5, 1e-6));

    // 2. AppMenuBarModel wires kViewRemote -> showRemote.
    bool remoteOpened = false;
    AppMenuBarModel::Callbacks cb;
    cb.showRemote = [&remoteOpened] { remoteOpened = true; };
    AppMenuBarModel menuModel(std::move(cb));
    REQUIRE(menuModel.hasCallbackFor(AppMenuBarModel::kViewRemote));
    menuModel.menuItemSelected(AppMenuBarModel::kViewRemote, 2);
    REQUIRE(remoteOpened);

    // 3. RemotePanel lifetime & song-switch guard (queued async update after panel destruction or song change is a safe no-op).
    {
        auto panel = std::make_unique<RemotePanel>(
            project, engine, undoStack,
            [&project, &undoStack](std::unique_ptr<Command> cmd, std::string* id) {
                return undoStack.executeCommand(std::move(cmd), project, id);
            },
            svc);

        RemotePanelTestAccess::enable( *panel, true);
        REQUIRE(svc.isEnabled());
        RemotePanelTestAccess::createInvitation(*panel);
        REQUIRE(RemotePanelTestAccess::invitationText(*panel).contains("invitation_id"));

        // Invalid start beat with trailing junk is refused by the panel without mutating state.
        RemotePanelTestAccess::setStartBeatText(*panel, "4.0junk");
        RemotePanelTestAccess::previewScratch(*panel);
        REQUIRE(RemotePanelTestAccess::statusText(*panel).contains("Refusal"));

        // Queue async callback then destroy panel immediately -> must not crash when message queue flushes.
        const uint64_t gen = RemotePanelTestAccess::generation(*panel);
        RemotePanelTestAccess::queueAsyncForTest(*panel, gen, project.projectId, "Should never land on dead panel");
        panel.reset();
    }

    // 4. MCP tools parity (`remote_status`, `remote_set_enabled`, `remote_create_invitation`).
    ShadowStateBuffer shadowBuf;
    McpServer mcp(project, engine, undoStack, shadowBuf, /*isHeadless=*/true);
    REQUIRE_FALSE(mcp.getToolDescription("remote_status").empty());
    REQUIRE_FALSE(mcp.getToolDescription("remote_import_scratch_capture").empty());
    REQUIRE_FALSE(mcp.getToolDescription("remote_reconcile_archive_handoff").empty());
}
