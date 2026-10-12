/*
==============================================================================
    test_f33c_sitting2_ducking_that_ducks.cpp
    Milestone F33c Sitting 2 -- ducking that ducks.

    WHAT THIS FILE COSTS (Rule 28). It constructs AudioEngines through
    TestFixtures::makeEngine() (heap, never the stack) and renders 110 blocks of
    512 samples entirely in memory. It opens no files, writes none, builds no
    MainComponent, scans no plugins and reads no corpus. Measured cost is in the
    sitting notes beside this file.

    THE NUMBERS, READ OFF THE REQUIREMENT (Rule 25).

      A duck of -6 dB is a promise to a musician: while the source plays, the
      ducked track sits at least 6 dB lower, and when the source stops it comes
      back. So the assertions are

          20*log10(loud / quiet) <= -6.0        while the source plays
          |20*log10(after / quiet)| <= 1.0      once the source stops

      -6.0 is the reduction handed to the command. 1.0 dB is "you cannot hear
      it did not come all the way back". Neither number is read back from the
      compressor, so these assertions still know the right answer on the day
      the compressor's arithmetic is wrong -- which is the whole point, because
      the arithmetic that picks the threshold lives in the command under test.

      The first phase is also asserted to be genuinely loud before anything is
      compared to it. Without that, a render of silence would satisfy every
      ratio below.

    WHAT MAKES IT GO RED. Take the rebuildDuckCompressor() call out of
    SetDuckingCommand::execute and the switch goes back to writing three fields
    nothing reads -- the ducked track never moves. That was done by hand; the
    reading is in the sitting notes.

    ONE MORE COST NOTE. It reads two free functions out of
    ui/InsertSlotListComponent.h and builds NO component to do it. An earlier
    version of that case constructed an InsertSlotListComponent; its shard ran
    all forty of its cases and then hung for 1200 s at teardown, on a JUCE GUI
    object with no ScopedJuceInitialiser_GUI around it. The naming moved out of
    the component instead.

    WHAT THIS FILE DOES NOT GUARD. The parameter-order case constructs the
    command directly, so it pins the CONSTRUCTOR's order and not the two call
    sites that had it backwards. The MCP call site gets its own case, driven
    through a headless server, which does turn red if McpServer.cpp's two bools
    are transposed again. The GUI call site in MainComponent.cpp has no such
    case -- reaching it means a MainComponent and a click, which is F44's
    business -- so it is covered by grep and by Sowily's half, and this comment
    says so rather than letting the file look more thorough than it is.
==============================================================================
*/

#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>
#include <state/StateModels.h>
#include <state/CommandVocabulary.h>
#include <state/UndoStack.h>
#include <engine/AudioEngine.h>
#include <agent/McpServer.h>
#include <shadow/ShadowState.h>
#include <ui/InsertSlotListComponent.h>
#include <cmath>

#include "TestFixtures.h"

using namespace MusiqueBox;
using Catch::Approx;

namespace {

constexpr int kBlock = 512;
constexpr double kSampleRate = 44100.0;

/** A live-input track, so a test can drive its audio a block at a time without
    a region, a file, or a transport. */
Track makeLiveTrack(const std::string& id, const std::string& name) {
    Track t;
    t.id = id;
    t.name = name;
    t.type = TrackType::Audio;
    t.isArmed = true;
    t.inputChannel = 0;
    t.volumeDb = 0.0f;
    return t;
}

const ProcessedTrackInfo* findProcessed(const ProcessedTrackListState& state, const std::string& id) {
    for (const auto& t : state.tracks) {
        if (t.id == id) return &t;
    }
    return nullptr;
}

void fillConstant(juce::AudioBuffer<float>& buf, float value) {
    for (int ch = 0; ch < buf.getNumChannels(); ++ch) {
        for (int i = 0; i < buf.getNumSamples(); ++i) buf.setSample(ch, i, value);
    }
}

/** Renders `blocks` blocks with the source track at `sourceLevel` and the
    ducked track holding a steady tone, and returns the ducked track's peak over
    the LAST block only -- so what is measured is the level the compressor has
    settled to, not the moment it was still moving. */
float renderPhase(AudioEngine& engine, const ProcessedTrackListState& state,
                  const ProcessedTrackInfo& source, const ProcessedTrackInfo& ducked,
                  float sourceLevel, float toneLevel, int blocks) {
    juce::AudioBuffer<float> srcIn(2, kBlock), srcOut(2, kBlock);
    juce::AudioBuffer<float> duckIn(2, kBlock), duckOut(2, kBlock);
    float lastPeak = 0.0f;
    for (int b = 0; b < blocks; ++b) {
        fillConstant(srcIn, sourceLevel);
        fillConstant(duckIn, toneLevel);
        srcOut.clear();
        duckOut.clear();
        // The source is rendered first every block: its post-FX buffer is what
        // feeds the sidechain, so a block that ducked before the source played
        // would be ducking against the previous block's audio.
        engine.renderSingleTrackForTest(source, state, srcIn, srcOut, 0.0, kBlock, srcOut, false);
        engine.renderSingleTrackForTest(ducked, state, duckIn, duckOut, 0.0, kBlock, duckOut, false);
        lastPeak = duckOut.getMagnitude(0, kBlock);
    }
    return lastPeak;
}

float dbBetween(float measured, float reference) {
    return 20.0f * std::log10(std::max(1e-6f, measured) / std::max(1e-6f, reference));
}

/** The two tracks, the source marked and the other ducked under it, with the
    engine synced -- the state every level case starts from. */
bool armDucking(ProjectState& project, AudioEngine& engine, UndoStack& stack, float reductionDb) {
    if (!stack.executeCommand(std::make_unique<SetDuckingCommand>(engine, "trk_vocal", false, true, ""), project)) return false;
    return stack.executeCommand(std::make_unique<SetDuckingCommand>(engine, "trk_pad", true, false, "", reductionDb), project);
}

} // namespace

TEST_CASE("F33c s2: the band gets out of the way when the vocal comes in", "[f33c_sitting2][ducking][dsp]") {
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    engine.prepareToPlay(kSampleRate, kBlock);

    ProjectState project;
    UndoStack stack;
    project.tracks.push_back(makeLiveTrack("trk_vocal", "Vocal"));
    project.tracks.push_back(makeLiveTrack("trk_pad", "Pad"));

    REQUIRE(armDucking(project, engine, stack, -6.0f));

    const ProcessedTrackListState* state = engine.getTrackSnapshotHandlerForTest().getLatest();
    REQUIRE(state != nullptr);
    const ProcessedTrackInfo* vocal = findProcessed(*state, "trk_vocal");
    const ProcessedTrackInfo* pad = findProcessed(*state, "trk_pad");
    REQUIRE(vocal != nullptr);
    REQUIRE(pad != nullptr);

    // Phase 1: the vocal is silent. This is the pad's own level, and it has to
    // be a real one -- everything below is measured against it.
    float quiet = renderPhase(engine, *state, *vocal, *pad, 0.0f, 0.5f, 30);
    REQUIRE(quiet > 0.4f);

    // Phase 2: the vocal comes in, near full scale.
    float loud = renderPhase(engine, *state, *vocal, *pad, 0.9f, 0.5f, 40);
    REQUIRE(dbBetween(loud, quiet) <= -6.0f);

    // Phase 3: the vocal stops. The pad has to come back.
    float after = renderPhase(engine, *state, *vocal, *pad, 0.0f, 0.5f, 40);
    REQUIRE(std::fabs(dbBetween(after, quiet)) <= 1.0f);
}

TEST_CASE("F33c s2: a duck source is not a ducked track", "[f33c_sitting2][ducking][command]") {
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    ProjectState project;
    UndoStack stack;
    project.tracks.push_back(makeLiveTrack("trk_vocal", "Vocal"));

    // The guard for the inversion this sitting removed. Both call sites used to
    // hand the constructor these two the other way round, so asking for a duck
    // SOURCE produced a track marked DUCKED -- and serializeProject wrote that
    // into the file. An edit that transposes them again turns this red.
    REQUIRE(stack.executeCommand(
        std::make_unique<SetDuckingCommand>(engine, "trk_vocal", /*isDucked*/ false, /*isDuckSource*/ true, ""),
        project));
    REQUIRE(project.tracks[0].isDuckSource);
    REQUIRE_FALSE(project.tracks[0].isDucked);
    REQUIRE(project.tracks[0].inserts.empty());
}

TEST_CASE("F33c s2: turning ducking off removes only what the switch put there", "[f33c_sitting2][ducking][command]") {
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    ProjectState project;
    UndoStack stack;
    project.tracks.push_back(makeLiveTrack("trk_vocal", "Vocal"));
    project.tracks.push_back(makeLiveTrack("trk_pad", "Pad"));

    // A compressor Sowily placed himself, for his own reasons.
    InsertEffect mine;
    mine.id = "fx_mine";
    mine.type = EffectType::Compressor;
    project.tracks[1].inserts.push_back(mine);

    REQUIRE(armDucking(project, engine, stack, -6.0f));
    REQUIRE(project.tracks[1].inserts.size() == 2);
    REQUIRE(project.tracks[1].inserts[1].isDuckCompressor);
    REQUIRE(project.tracks[1].inserts[1].sidechainTrackId == "trk_vocal");
    REQUIRE(project.tracks[1].inserts[1].id != "fx_mine");

    REQUIRE(stack.executeCommand(
        std::make_unique<SetDuckingCommand>(engine, "trk_pad", false, false, ""), project));
    REQUIRE_FALSE(project.tracks[1].isDucked);
    REQUIRE(project.tracks[1].duckSourceTrackId.empty());
    REQUIRE(project.tracks[1].inserts.size() == 1);
    REQUIRE(project.tracks[1].inserts[0].id == "fx_mine");
}

TEST_CASE("F33c s2: a duck with nothing to duck under is refused by name", "[f33c_sitting2][ducking][command]") {
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    ProjectState project;
    UndoStack stack;
    project.tracks.push_back(makeLiveTrack("trk_pad", "Pad"));

    // No track is the source, and the GUI's menu names none. The old command
    // wrote isDucked = true and returned true, which is a switch that reports
    // success for work it did not do.
    REQUIRE_FALSE(stack.executeCommand(
        std::make_unique<SetDuckingCommand>(engine, "trk_pad", true, false, ""), project));
    REQUIRE(stack.getLastErrorMsg().find("duck source") != std::string::npos);
    REQUIRE_FALSE(project.tracks[0].isDucked);
    REQUIRE(project.tracks[0].inserts.empty());
}

TEST_CASE("F33c s2: an agent asking for a duck source gets a duck source", "[f33c_sitting2][ducking][mcp]") {
    // This is the case that pins McpServer.cpp's call site. It handed the
    // constructor (is_duck_source, is_ducked) where (isDucked, isDuckSource) was
    // expected, so an agent marking a source got a track marked DUCKED -- and
    // serializeProject wrote the inversion into the file. Transpose those two
    // arguments again and this case goes red.
    ProjectState project;
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    UndoStack stack;
    ShadowStateBuffer shadow;
    McpServer server(project, engine, stack, shadow, true);
    project.tracks.push_back(makeLiveTrack("trk_vocal", "Vocal"));
    project.tracks.push_back(makeLiveTrack("trk_pad", "Pad"));

    server.processLine(R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":)"
                       R"({"name":"set_ducking","arguments":{"track_id":"trk_vocal","is_duck_source":true}}})");
    REQUIRE(project.tracks[0].isDuckSource);
    REQUIRE_FALSE(project.tracks[0].isDucked);

    server.processLine(R"({"jsonrpc":"2.0","id":2,"method":"tools/call","params":)"
                       R"({"name":"set_ducking","arguments":{"track_id":"trk_pad","is_ducked":true,)"
                       R"("duck_source_track_id":"trk_vocal"}}})");
    REQUIRE(project.tracks[1].isDucked);
    REQUIRE_FALSE(project.tracks[1].isDuckSource);
    REQUIRE(project.tracks[1].inserts.size() == 1);
    REQUIRE(project.tracks[1].inserts[0].sidechainTrackId == "trk_vocal");
}

TEST_CASE("F33c s2: a source that names no track is refused, not pointed at nothing", "[f33c_sitting2][ducking][command]") {
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    ProjectState project;
    UndoStack stack;
    project.tracks.push_back(makeLiveTrack("trk_pad", "Pad"));

    // A compressor whose sidechain resolves to no meter index detects from the
    // signal it is compressing instead -- so accepting this would hand back a
    // plain compressor wearing a duck's name.
    REQUIRE_FALSE(stack.executeCommand(
        std::make_unique<SetDuckingCommand>(engine, "trk_pad", true, false, "trk_ghost"), project));
    REQUIRE(stack.getLastErrorMsg().find("trk_ghost") != std::string::npos);
    REQUIRE(project.tracks[0].inserts.empty());

    REQUIRE_FALSE(stack.executeCommand(
        std::make_unique<SetDuckingCommand>(engine, "trk_pad", true, false, "trk_pad"), project));
    REQUIRE(stack.getLastErrorMsg().find("itself") != std::string::npos);
    REQUIRE(project.tracks[0].inserts.empty());
}

TEST_CASE("F33c s2: the duck is still there, and still pointing the right way, after a reload", "[f33c_sitting2][ducking][serialization]") {
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    ProjectState project;
    UndoStack stack;
    project.tracks.push_back(makeLiveTrack("trk_vocal", "Vocal"));
    project.tracks.push_back(makeLiveTrack("trk_pad", "Pad"));
    REQUIRE(armDucking(project, engine, stack, -6.0f));

    ProjectState reloaded;
    REQUIRE(deserializeProject(serializeProject(project, 0.0, false), reloaded));

    REQUIRE(reloaded.tracks[0].isDuckSource);
    REQUIRE_FALSE(reloaded.tracks[0].isDucked);
    REQUIRE(reloaded.tracks[1].isDucked);
    REQUIRE_FALSE(reloaded.tracks[1].isDuckSource);
    REQUIRE(reloaded.tracks[1].duckSourceTrackId == "trk_vocal");
    REQUIRE(reloaded.tracks[1].inserts.size() == 1);
    // Without this the switch would not know which compressor it owns after a
    // reload, and turning ducking off would leave it behind, still ducking.
    REQUIRE(reloaded.tracks[1].inserts[0].isDuckCompressor);
    REQUIRE(reloaded.tracks[1].inserts[0].sidechainTrackId == "trk_vocal");
}

TEST_CASE("F33c s2: the mixer says which compressor is the duck", "[f33c_sitting2][ducking][ui]") {
    // Sowily turned ducking on, looked, and said "I have no idea if it worked".
    // He was right to: the switch's compressor read "Compressor", exactly like
    // one he had placed himself, so the one surface that could confirm a duck
    // exists could not tell it from anything else.
    //
    // This asserts the NAME, not a component. The first version of this case
    // built an InsertSlotListComponent to read the string back; its shard ran
    // all forty of its cases and then hung for 1200 s at teardown, because a
    // JUCE component in the shared test process needs a
    // ScopedJuceInitialiser_GUI it did not have. Rule 28's answer is to stop
    // spending what the process cannot afford, so the naming moved out of the
    // component and this reads it where it now lives.
    InsertEffect mine;
    mine.id = "fx_mine";
    mine.type = EffectType::Compressor;

    InsertEffect duck;
    duck.id = "fx_duck";
    duck.type = EffectType::Compressor;
    duck.isDuckCompressor = true;
    duck.sidechainTrackId = "trk_vocal";

    // Both are Compressors. They must not read the same, or the mixer is back
    // to being unable to answer the only question Sowily had.
    REQUIRE(insertDisplayName(mine) == "Compressor");
    REQUIRE(insertDisplayName(duck) == "Compressor (Duck)");
    REQUIRE(insertDisplayName(mine) != insertDisplayName(duck));

    // The tooltip names what it is listening to, and says how to get rid of it.
    REQUIRE(insertSlotTooltip(mine).isEmpty());
    REQUIRE(insertSlotTooltip(duck).contains("trk_vocal"));
    REQUIRE(insertSlotTooltip(duck).contains("Remove Ducking"));

    // A duck whose source went missing still says it is a duck rather than
    // naming an empty track.
    InsertEffect orphan = duck;
    orphan.sidechainTrackId.clear();
    REQUIRE(insertDisplayName(orphan) == "Compressor (Duck)");
    REQUIRE(insertSlotTooltip(orphan).contains("the duck source"));
}

TEST_CASE("F33c s2: undo takes the duck back, and every field with it", "[f33c_sitting2][ducking][undo]") {
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    ProjectState project;
    UndoStack stack;
    project.tracks.push_back(makeLiveTrack("trk_vocal", "Vocal"));
    project.tracks.push_back(makeLiveTrack("trk_pad", "Pad"));
    REQUIRE(armDucking(project, engine, stack, -6.0f));

    REQUIRE(stack.undo(project));
    REQUIRE_FALSE(project.tracks[1].isDucked);
    REQUIRE(project.tracks[1].duckSourceTrackId.empty());
    REQUIRE(project.tracks[1].inserts.empty());

    REQUIRE(stack.undo(project));
    REQUIRE_FALSE(project.tracks[0].isDuckSource);

    REQUIRE(stack.redo(project));
    REQUIRE(project.tracks[0].isDuckSource);
    REQUIRE(stack.redo(project));
    REQUIRE(project.tracks[1].isDucked);
    REQUIRE(project.tracks[1].inserts.size() == 1);
    REQUIRE(project.tracks[1].inserts[0].sidechainTrackId == "trk_vocal");
}
