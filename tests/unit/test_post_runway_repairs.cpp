/**
 * test_post_runway_repairs.cpp -- repairs from the 2026-10-31 post-runway review
 * (docs/superpowers/specs/2026-10-31-tocco-review-post-runway-claude.md).
 *
 * Cost / fixture declaration (Rule 28):
 *   - Heap engine from TestFixtures::makeEngine(); tiny 256-sample render blocks.
 *   - Temporary folders under tests/temp/post-runway-* removed on exit.
 *   - Expected incremental suite cost: < 1 second.
 */
#include <catch2/catch_test_macros.hpp>

#include "TestFixtures.h"
#include <remote/RemoteService.h>
#include <agent/McpServer.h>
#include <agent/SongSwitch.h>
#include <shadow/ShadowStateBuffer.h>
#include <state/CommandVocabulary.h>
#include <state/UndoStack.h>
#include <state/ProjectPersistence.h>
#include <state/PathUtils.h>
#include "F68MixFixtures.h"

#include <cmath>
#include <engine/MockPluginSupport.h>
#include <state/LoopSearch.h>
#include <state/LoopLibrary.h>

using namespace MusiqueBox;

TEST_CASE("Post-runway: loop search includes musical roles and tags", "[post_runway][quality_search]") {
    LoopAsset loop; loop.name = "Pocket 01"; loop.filename = "pocket.wav";
    loop.role = "Drums"; loop.tags = {"acoustic", "shuffle"};
    CHECK(loopMatchesSearch(loop, " drums "));
    CHECK(loopMatchesSearch(loop, "SHUFFLE"));
    CHECK(loopMatchesSearch(loop, "Pocket"));
    CHECK_FALSE(loopMatchesSearch(loop, "guitar"));
}

TEST_CASE("Post-runway: stopped monitoring holds track and master automation at the playhead", "[post_runway][quality_audio]") {
    ProjectState song; Track track; track.id = "monitor"; track.type = TrackType::Audio;
    track.isArmed = true; track.monitorInput = true; track.inputChannel = 0; track.inputChannelCount = 1;
    const std::vector<AutomationPoint> points = {{"quiet", 0, -60, "linear"}, {"loud", 4, 0, "linear"}};
    track.automationLanes.push_back({"volume", points}); song.tracks.push_back(track);
    song.masterAutomationLanes.push_back({"volume", points});
    auto engine = F68::liveEngine(song);
    juce::AudioBuffer<float> input(1, 512), output(2, 512); juce::MidiBuffer midi;
    juce::FloatVectorOperations::fill(input.getWritePointer(0), 0.5f, 512);
    engine->setPlayheadBeats(4);
    for (int i = 0; i < 4; ++i) engine->processBlock(input, output, midi);
    CHECK(output.getMagnitude(0, 512) > 0.49f);
    CHECK(engine->getPlayheadBeats() == 4);
    engine->setPlayheadBeats(0);
    engine->processBlock(input, output, midi);
    CHECK(output.getMagnitude(0, 512) < 0.0001f);
}

TEST_CASE("Post-runway: built-in effects hear hosted instrument audio", "[post_runway][quality_audio]") {
    auto engine = TestFixtures::makeEngine();
    engine->prepareToPlay(44100, 512);
    auto& dsp = engine->getTrackDspForTest(0);
    juce::PluginDescription desc; desc.name = "Mock Synth"; desc.isInstrument = true;
    desc.fileOrIdentifier = "Mock Synth_mock_identifier";
    auto instrument = MockPlugins::create(desc);
    REQUIRE(instrument != nullptr);
    instrument->prepareToPlay(44100, 512);
    juce::AudioBuffer<float> audio(2, 512); audio.clear();
    juce::MidiBuffer notes; notes.addEvent(juce::MidiMessage::noteOn(1, 69, 1.0f), 0);
    instrument->processBlock(audio, notes);
    REQUIRE(audio.getMagnitude(0, 512) > 0.01f);
    dsp.hostedPlugins[0].instance = instrument.release();
    dsp.hostedPlugins[0].isInstrument = true;
    std::strcpy(dsp.hostedPlugins[0].id, "instrument"); dsp.numHostedPlugins = 1;
    ProcessedTrackInfo track{}; track.id = "synth"; track.meterIndex = 0;
    ProcessedInsert gate{}; gate.id = "gate"; gate.type = EffectType::Gate;
    gate.gateThreshold = 0; gate.gateHold = 0; gate.gateRelease = 1; gate.gateRange = -80;
    track.inserts.push_back(gate);
    for (int i = 0; i < 20; ++i) engine->applyTrackDspForTest(dsp, track, audio, 512, 0);
    CHECK(audio.getMagnitude(0, 512) < 0.001f);
}

TEST_CASE("Post-runway: hosted effects follow the displayed insert order", "[post_runway][quality_audio]") {
    auto engine = TestFixtures::makeEngine(); engine->prepareToPlay(44100, 512);
    auto& dsp = engine->getTrackDspForTest(0);
    juce::PluginDescription desc; desc.name = "Mock EQ";
    desc.fileOrIdentifier = "Mock EQ_mock_identifier";
    auto effect = MockPlugins::create(desc); REQUIRE(effect != nullptr);
    effect->prepareToPlay(44100, 512); effect->getParameters()[0]->setValue(0);
    dsp.hostedPlugins[0].instance = effect.release();
    std::strcpy(dsp.hostedPlugins[0].id, "half"); dsp.numHostedPlugins = 1;
    ProcessedTrackInfo track{}; track.id = "audio"; track.meterIndex = 0;
    ProcessedInsert half{}; half.id = "half"; half.type = EffectType::VstPlugin;
    ProcessedInsert limiter{}; limiter.id = "limit"; limiter.type = EffectType::Limiter;
    limiter.limiterCeiling = -12.0412f;
    track.inserts = {half, limiter};
    juce::AudioBuffer<float> audio(2, 512);
    for (int block = 0; block < 20; ++block) {
        for (int ch = 0; ch < 2; ++ch) juce::FloatVectorOperations::fill(audio.getWritePointer(ch), 1.0f, 512);
        engine->applyTrackDspForTest(dsp, track, audio, 512, 0);
    }
    // Half gain THEN a quarter-scale ceiling produces a quarter, not an eighth.
    CHECK(audio.getMagnitude(0, 512) > 0.24f);
    CHECK(audio.getMagnitude(0, 512) < 0.26f);
}

namespace {

struct TempDirGuard {
    juce::File dir;
    explicit TempDirGuard(const std::string& prefix) {
        dir = juce::File::getCurrentWorkingDirectory()
                  .getChildFile("tests/temp")
                  .getChildFile(juce::String(prefix) + "-" + juce::Uuid().toString());
        REQUIRE(dir.createDirectory().wasOk());
    }
    ~TempDirGuard() { dir.deleteRecursively(); }
};

float renderRms(AudioEngine& engine, int numBlocks = 6, int blockSize = 256) {
    juce::AudioBuffer<float> inBuf(2, blockSize), outBuf(2, blockSize);
    juce::MidiBuffer midi;
    double sumSq = 0.0;
    int total = 0;
    for (int b = 0; b < numBlocks; ++b) {
        inBuf.clear();
        outBuf.clear();
        engine.processBlock(inBuf, outBuf, midi);
        for (int i = 0; i < blockSize; ++i) {
            const float l = outBuf.getSample(0, i), r = outBuf.getSample(1, i);
            sumSq += (l * l + r * r) * 0.5;
            ++total;
        }
    }
    return static_cast<float>(std::sqrt(sumSq / total));
}

juce::var command(const std::string& token, int64_t seq, const ProjectState& song,
                  int64_t revision, const std::string& action) {
    juce::DynamicObject::Ptr o = new juce::DynamicObject();
    o->setProperty("session_token", juce::String(token));
    o->setProperty("sequence", static_cast<juce::int64>(seq));
    o->setProperty("project_id", juce::String(song.projectId));
    o->setProperty("song_session", static_cast<juce::int64>(currentSongSession()));
    o->setProperty("expected_revision", static_cast<juce::int64>(revision));
    o->setProperty("action", juce::String(action));
    return juce::var(o.get());
}

} // namespace

TEST_CASE("Post-runway: a phone collects its token over HTTP after desktop confirmation, once, and only with its own poll secret",
          "[post_runway][remote]") {
    TempDirGuard tmp("post-runway-pair");
    ProjectState song;
    song.projectId = "proj_pair";
    auto engineOwner = TestFixtures::makeEngine();
    RemoteService svc(tmp.dir);
    svc.setEnabled(true, &song, engineOwner.get());

    const juce::var inv = svc.createInvitation("Phone", 60000);
    // What a person types on the phone: the invitation ID and code shown on the desktop.
    const juce::var req = svc.requestPairing(inv["invitation_id"].toString().toStdString(),
                                             inv["pairing_code"].toString().toStdString(),
                                             "", "Phone", "android_web");
    REQUIRE(req["status"].toString() == "pending_confirmation");
    REQUIRE_FALSE(req.hasProperty("session_token"));
    const std::string sessionId = req["session_id"].toString().toStdString();
    const std::string pollSecret = req["poll_secret"].toString().toStdString();
    REQUIRE_FALSE(pollSecret.empty());

    CHECK(svc.pollPairing(sessionId, pollSecret)["status"].toString() == "pending_confirmation");

    // The desktop panel's Confirm button calls exactly this, and shows only "reason".
    REQUIRE(svc.confirmPairing(sessionId, true)["status"].toString() == "ok");

    // Someone else on the Wi-Fi who learned the session id cannot collect the token.
    CHECK(svc.pollPairing(sessionId, "poll_guess")["status"].toString() == "refused");
    CHECK(svc.pollPairing(sessionId, "")["status"].toString() == "refused");

    const juce::var collected = svc.pollPairing(sessionId, pollSecret);
    REQUIRE(collected["status"].toString() == "ok");
    const std::string token = collected["session_token"].toString().toStdString();
    REQUIRE(token.rfind("tok_", 0) == 0);
    CHECK(svc.pollPairing(sessionId, pollSecret)["code"].toString() == "token_already_delivered");

    // The collected token really controls the song.
    UndoStack stack;
    const juce::var hb = svc.handleRemoteRequest(
        command(token, 1, song, static_cast<int64_t>(stack.getVersion()), "session.heartbeat"),
        song, *engineOwner, stack);
    CHECK(hb["status"].toString() == "ok");
}

TEST_CASE("Post-runway: a note-off and Stop sent with a stale revision still silence the companion's note",
          "[post_runway][remote]") {
    TempDirGuard tmp("post-runway-noteoff");
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    engine.prepareToPlay(44100.0, 256);
    ProjectState song;
    song.projectId = "proj_noteoff";
    Track lead;
    lead.id = "trk_lead";
    lead.name = "Lead";
    lead.type = TrackType::Midi;
    lead.synthAttack = 0.005f;
    lead.synthRelease = 0.01f;
    song.tracks.push_back(lead);
    syncEngineTracks(song, engine);
    UndoStack stack;
    RemoteService svc(tmp.dir);
    svc.setEnabled(true, &song, &engine);

    const juce::var inv = svc.createInvitation("Phone", 60000);
    const juce::var req = svc.requestPairing(inv["invitation_id"].toString().toStdString(),
                                             inv["pairing_code"].toString().toStdString(),
                                             inv["invitation_secret"].toString().toStdString(),
                                             "Phone", "ios_safari");
    const std::string token = svc.confirmPairing(req["session_id"].toString().toStdString(), true)
                                  ["session_token"].toString().toStdString();

    engine.setPlaying(true);
    const int64_t revisionAtPress = static_cast<int64_t>(stack.getVersion());
    juce::var on = command(token, 1, song, revisionAtPress, "performance.note_on");
    on.getDynamicObject()->setProperty("track_id", "trk_lead");
    on.getDynamicObject()->setProperty("pitch", 69);
    on.getDynamicObject()->setProperty("velocity", 0.9);
    REQUIRE(svc.handleRemoteRequest(on, song, engine, stack)["status"].toString() == "ok");
    REQUIRE(renderRms(engine) > 0.005f);

    // The person at the desktop edits the song while the key is held.
    REQUIRE(stack.executeCommand(std::make_unique<SetTrackEditLockCommand>("trk_lead", false), song));
    REQUIRE(static_cast<int64_t>(stack.getVersion()) != revisionAtPress);

    juce::var off = command(token, 2, song, revisionAtPress, "performance.note_off");
    off.getDynamicObject()->setProperty("track_id", "trk_lead");
    off.getDynamicObject()->setProperty("pitch", 69);
    const juce::var offRes = svc.handleRemoteRequest(off, song, engine, stack);
    CHECK(offRes["status"].toString() == "ok");
    CHECK(renderRms(engine) < 0.0001f);

    const juce::var stopRes = svc.handleRemoteRequest(
        command(token, 3, song, revisionAtPress, "transport.stop"), song, engine, stack);
    CHECK(stopRes["status"].toString() == "ok");
    CHECK_FALSE(engine.isPlaying());
}

TEST_CASE("Post-runway: the agent's distribute_lyrics obeys the edit lock and is one Undo step",
          "[post_runway][mcp][lyrics]") {
    auto engineOwner = TestFixtures::makeEngine();
    ProjectState song;
    song.projectId = "proj_lyrics";
    Track voice;
    voice.id = "trk_voice";
    voice.name = "Voice";
    voice.type = TrackType::Midi;
    Region region;
    region.id = "rgn_voice";
    region.type = RegionType::Midi;
    region.lengthBeats = 4.0;
    for (int i = 0; i < 2; ++i) {
        MidiNote note;
        note.id = "n" + std::to_string(i);
        note.startBeat = static_cast<double>(i);
        note.lengthBeats = 1.0;
        note.pitch = 60 + i;
        region.midiNotes.push_back(note);
    }
    voice.regions.push_back(region);
    song.tracks.push_back(voice);

    UndoStack stack;
    ShadowStateBuffer shadow;
    McpServer server(song, *engineOwner, stack, shadow, true);
    const std::string call = R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"distribute_lyrics",)"
                             R"("arguments":{"region_id":"rgn_voice","syllables":"hel-lo"}}})";
    auto lyricOf = [&](int i) { return song.tracks[0].regions[0].midiNotes[static_cast<size_t>(i)].lyric; };

    // Locked: refused, nothing written.
    REQUIRE(stack.executeCommand(std::make_unique<SetTrackEditLockCommand>("trk_voice", true), song));
    server.processLine(call);
    CHECK(lyricOf(0).empty());

    // Unlocked: written as one Undo step, and Undo takes back the lyrics, not an older edit.
    REQUIRE(stack.executeCommand(std::make_unique<SetTrackEditLockCommand>("trk_voice", false), song));
    const uint64_t before = stack.getVersion();
    server.processLine(call);
    REQUIRE(lyricOf(0) == "hel");
    CHECK(stack.getVersion() == before + 1);
    REQUIRE(stack.undo(song));
    CHECK(lyricOf(0).empty());
    CHECK_FALSE(song.tracks[0].editLocked);
}

// ---------------------------------------------------------------------------
// 2026-11-01 second pass: findings 6, 7, 12, 13 of the post-runway review.
// ---------------------------------------------------------------------------

namespace {

/** A reversed, non-looping audio clip: timeline beats 4..12 play source beats 10 down to 2. */
Region reversedClip() {
    Region r;
    r.id = "rev";
    r.type = RegionType::Audio;
    r.fileReference = "audio/voice.wav";
    r.startBeat = 4.0;
    r.lengthBeats = 8.0;
    r.clipStartBeat = 2.0;
    r.reversed = true;
    return r;
}

ProjectState songWithClip(const Region& clip) {
    ProjectState song;
    song.projectId = "proj_reverse";
    Track t;
    t.id = "trk";
    t.name = "Voice";
    t.type = TrackType::Audio;
    t.regions.push_back(clip);
    song.tracks.push_back(t);
    return song;
}

/** The source beat a reversed, non-looping region plays at timeline beat `t` (AudioEngine
 *  regionStretchNeed: the window [clipStart, clipStart + length] played backwards). */
double reversedSourceAt(const Region& r, double t) {
    return r.clipStartBeat + r.lengthBeats - (t - r.startBeat);
}

const Region* regionPlayingAt(const ProjectState& song, double t) {
    for (const auto& r : song.tracks[0].regions)
        if (t >= r.startBeat && t < r.startBeat + r.lengthBeats) return &r;
    return nullptr;
}

/** Every quarter beat of [from, to) plays the same source beat it did in `original`. */
void requireSameSourceEverywhere(const ProjectState& song, const Region& original, double from, double to) {
    for (double t = from + 0.125; t < to; t += 0.25) {
        const Region* r = regionPlayingAt(song, t);
        REQUIRE(r != nullptr);
        CHECK(std::abs(reversedSourceAt(*r, t) - reversedSourceAt(original, t)) < 1e-9);
    }
}

} // namespace

TEST_CASE("Post-runway 7: Split, Trim and Join leave a reversed clip playing what it played",
          "[post_runway][reverse]") {
    const Region original = reversedClip();

    SECTION("Split keeps each half where it was, and Join puts the clip back") {
        auto song = songWithClip(original);
        SplitRegionCommand split("rev", 7.0, "rev2");
        REQUIRE(split.execute(song));
        requireSameSourceEverywhere(song, original, 4.0, 12.0);

        JoinRegionsCommand join("trk", "rev", "rev2");
        REQUIRE(join.execute(song));
        REQUIRE(song.tracks[0].regions.size() == 1);
        CHECK(song.tracks[0].regions[0].clipStartBeat == original.clipStartBeat);
        CHECK(song.tracks[0].regions[0].lengthBeats == original.lengthBeats);
        requireSameSourceEverywhere(song, original, 4.0, 12.0);
    }
    SECTION("Trimming the left edge removes the left of what is heard") {
        auto song = songWithClip(original);
        TrimRegionCommand trim("rev", 6.0, 12.0);
        REQUIRE(trim.execute(song));
        requireSameSourceEverywhere(song, original, 6.0, 12.0);
    }
    SECTION("Trimming the right edge removes the right of what is heard") {
        auto song = songWithClip(original);
        TrimRegionCommand trim("rev", 4.0, 9.0);
        REQUIRE(trim.execute(song));
        requireSameSourceEverywhere(song, original, 4.0, 9.0);
    }
    SECTION("Join refuses a reversed clip and a forward clip instead of flipping one") {
        auto song = songWithClip(original);
        SplitRegionCommand split("rev", 7.0, "rev2");
        REQUIRE(split.execute(song));
        song.tracks[0].regions[1].reversed = false;
        JoinRegionsCommand join("trk", "rev", "rev2");
        REQUIRE_FALSE(join.execute(song));
        CHECK(join.getErrorMessage().find("reversed") != std::string::npos);
        CHECK(song.tracks[0].regions.size() == 2);
    }
}

TEST_CASE("Post-runway 12: an armed track cannot be locked, so a take in progress is never orphaned",
          "[post_runway][lock]") {
    ProjectState song;
    Track keys;
    keys.id = "keys";
    keys.name = "Keys";
    keys.type = TrackType::Midi;
    keys.isArmed = true;
    song.tracks.push_back(keys);
    UndoStack stack;

    REQUIRE_FALSE(stack.executeCommand(std::make_unique<SetTrackEditLockCommand>("keys", true), song));
    CHECK(stack.getLastErrorMsg().find("armed") != std::string::npos);
    CHECK_FALSE(song.tracks[0].editLocked);

    song.tracks[0].isArmed = false;
    REQUIRE(stack.executeCommand(std::make_unique<SetTrackEditLockCommand>("keys", true), song));
    // Unlocking is never refused, armed or not.
    song.tracks[0].isArmed = true;
    REQUIRE(stack.executeCommand(std::make_unique<SetTrackEditLockCommand>("keys", false), song));
}

TEST_CASE("Post-runway 6: a bus sent to another bus plays through that bus, not straight to the master",
          "[post_runway][mix]") {
    F68::TempSong tmp;
    auto song = F68::emptySong(tmp.root);
    const auto tone = F68::writeTone(tmp.root, "tone440.wav", 440.0, 0.5f, 4.0);
    auto source = F68::toneTrack("src", tone, 8.0);
    source.outputTrackId = "busA";
    auto busA = F68::busTrack("busA");
    busA.outputTrackId = "busB";
    auto busB = F68::busTrack("busB");
    song.tracks = {source, busA, busB};

    auto heard = [&](bool muteB) {
        song.tracks[2].isMuted = muteB;
        auto engine = F68::liveEngine(song);
        const auto out = F68::renderLive(*engine, 0.0, F68::kBeat * 2);
        return F68::toneLevel(out, 0, 440.0, F68::kBeat);
    };
    CHECK(heard(false) > 0.05f);    // the chain reaches the master
    CHECK(heard(true) < 0.001f);    // and muting the LAST bus silences it: it really goes through B

    SECTION("a loop of buses does not lose the sound or hang") {
        song.tracks[2].outputTrackId = "busA";   // A -> B -> A
        CHECK(heard(false) > 0.05f);
    }
}

namespace {
juce::File gUndoTarget, gMarkerTarget;
/** A folder holding one file cannot be overwritten or removed by a file move. */
void plantFolderAt(const juce::File& where) {
    where.deleteFile();
    where.createDirectory();
    where.getChildFile("in-the-way.txt").replaceWithText("x");
}
/** At the "undo" step: the save marker cannot be installed next (so the save fails), and
 *  the undo file just installed is replaced by a folder (so putting the old one back fails). */
void blockAtUndoStep(const char* step) {
    if (std::string(step) != "undo") return;
    plantFolderAt(gMarkerTarget);
    plantFolderAt(gUndoTarget);
}
} // namespace

TEST_CASE("Post-runway 13: a save that fails part-way keeps the song and every copy it could not put back",
          "[post_runway][save]") {
    TempDirGuard tmp("post-runway-save");
    const auto dest = tmp.dir.getChildFile("song.tocco");
    ProjectState song;
    song.projectId = "proj_save13";
    song.bpm = 100.0;
    REQUIRE(saveProjectTransaction(song, dest, nullptr, nullptr, nullptr).success);
    const auto undoFile = juce::File(getProjectUndoHistoryFile(dest.getFullPathName().toStdString()));
    const juce::String songBefore = dest.loadFileAsString();
    const juce::String undoBefore = undoFile.loadFileAsString();
    REQUIRE(songBefore.isNotEmpty());
    REQUIRE(undoBefore.isNotEmpty());

    song.bpm = 140.0;
    gUndoTarget = undoFile;
    gMarkerTarget = dest.getSiblingFile(dest.getFileName() + ".commit.json");
    gMarkerTarget.deleteFile();
    setSaveStepObserverForTests(blockAtUndoStep);
    const auto failed = saveProjectTransaction(song, dest, nullptr, nullptr, nullptr);
    setSaveStepObserverForTests(nullptr);

    REQUIRE_FALSE(failed.success);
    CHECK(dest.loadFileAsString() == songBefore);          // the song was never moved away
    // The old undo file could not be put back; its copy must still exist, and the message says where.
    juce::Array<juce::File> kept;
    tmp.dir.findChildFiles(kept, juce::File::findFiles, true, "*.bak");
    bool undoCopyKept = false;
    for (const auto& f : kept) undoCopyKept = undoCopyKept || f.loadFileAsString() == undoBefore;
    CHECK(undoCopyKept);
    CHECK(failed.error.find(".save-") != std::string::npos);
}
