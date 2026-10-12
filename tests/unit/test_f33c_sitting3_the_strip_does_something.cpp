/*
==============================================================================
    test_f33c_sitting3_the_strip_does_something.cpp
    Milestone F33c Sitting 3 -- the rest of the master strip does something.

    WHAT THIS FILE COSTS (Rule 28). Every AudioEngine comes from
    TestFixtures::makeEngine() (heap, never the stack). Two cases write and read
    WAV files in a temporary folder and render four beats of audio in memory;
    the rest touch no disk at all. It builds no MainComponent, scans no plugins,
    reads no corpus, and starts no thread. Measured cost is in the sitting notes
    beside this file.

    THE ASSERTION THAT WOULD HAVE CAUGHT ALL OF THIS, AND WHY IT IS SHAPED THAT
    WAY. Six commands wrote a ProjectState field and returned true. The engine
    only found out at the next syncProjectGlobalState, which the GUI runs on
    new-project and load-project and nowhere else -- so pressing Mono did
    nothing you could hear until you saved the song and opened it again. Every
    case in rule 1's group therefore executes the command and then asks the
    ENGINE what it thinks, with no syncProjectGlobalState and no project load in
    between. That single missing question is what let all six ship.

    WHY THE UNDO ASSERTIONS GO THROUGH undoAndSync AND NOT UndoStack::undo.
    The spec asks these commands to call the engine setter "in execute and again
    in undo". They do -- and it made no difference, which is how this sitting
    found that UndoStack::executeCommand does not keep the command at all: it
    serialises the project before and after and pushes a SnapshotCommand, so
    **no Command::undo() in this program ever runs on the real undo path**.
    Tracks and MIDI notes survive that through a dirty flag and MainComponent's
    timer; the master's own state had nothing, so undoing Sum to Mono put the
    button back up and left the sound summed. undoAndSync is the one door every
    undo call site now uses, and these cases call what the buttons call.

    ONE EXCEPTION, STATED RATHER THAN HIDDEN. Reset Clip is dispatched through
    executeDirect, which pushes nothing, so it is not undoable in the app at
    all. Its case therefore drives the command object directly. The assertion is
    honest about what it covers: the command does what it says, and nothing here
    claims the button can be undone.

    THE NUMBERS, READ OFF THE REQUIREMENT (Rule 25).

      * Match LUFS. The reference file is built by taking the project's own
        rendered mix and multiplying every sample by 0.5. Half the amplitude is
        20*log10(2) = 6.02 dB quieter, by construction -- so the reference has
        to be turned UP by 6.02 dB to sit level with the mix, and that is what
        the assertion says, within the spec's 0.5 dB. The number comes from the
        fixture's arithmetic, not from
        AudioEngine::matchReferenceTrackLoudness, which is the function under
        test.

      * The EQ display. Its left edge is 20 Hz and its right edge is 20 kHz,
        logarithmically -- so the MIDDLE of the width is the geometric mean,
        sqrt(20 * 20000) = 632.46 Hz. Its top is +24 dB and its bottom -24 dB,
        linearly -- so a quarter of the way down is +12 dB. Both numbers are
        worked out by hand from the range the display advertises. Make the
        frequency mapping linear, or flip either axis, and these go red.

    WHAT MAKES IT GO RED. Delete any one engine call added by rule 1 and its
    case fails on the engine question while the ProjectState assertion beside it
    still passes -- which is exactly the state the program shipped in. Delete
    the validateSidechainGraph call in SetSidechainSourceCommand::execute and
    both cycle cases fail. The readings are in the sitting notes.

    WHAT THIS FILE DOES NOT GUARD. The EQ drag is proved through the free
    functions the component uses, not by constructing MasterEqCurveComponent and
    posting mouse events: F33c sitting 2 built a GUI component in a test and its
    shard ran all forty of its cases and then hung for 1200 s at teardown. So
    the mapping, the grab test and the clamp are pinned here, and the three
    mouse handlers that call them are covered by grep and by Sowily's half. That
    seam is F44's business, and this comment says so rather than letting the
    file look more thorough than it is.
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
#include <ui/MasterEqCurveComponent.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <cmath>
#include <cstdio>

#include "TestFixtures.h"

using namespace MusiqueBox;
using Catch::Approx;

namespace {

/** A temporary folder that takes itself away, however the case ends. */
struct ScopedTempFolder {
    juce::File dir;
    explicit ScopedTempFolder(const juce::String& prefix)
        : dir(juce::File::getSpecialLocation(juce::File::tempDirectory)
                  .getChildFile(prefix + juce::String(juce::Random::getSystemRandom().nextInt()))) {
        dir.createDirectory();
    }
    ~ScopedTempFolder() { dir.deleteRecursively(); }
};

void writeStereoWav(const juce::File& file, const juce::AudioBuffer<float>& buffer, double sampleRate = 44100.0) {
    juce::WavAudioFormat wavFormat;
    std::unique_ptr<juce::AudioFormatWriter> writer(
        wavFormat.createWriterFor(new juce::FileOutputStream(file), sampleRate, 2, 16, {}, 0));
    REQUIRE(writer != nullptr);
    writer->writeFromAudioSampleBuffer(buffer, 0, buffer.getNumSamples());
}

/** A 440 Hz sine at the given amplitude, two channels, `seconds` long. */
juce::AudioBuffer<float> makeSine(float amplitude, double seconds) {
    int samples = static_cast<int>(44100.0 * seconds);
    juce::AudioBuffer<float> buf(2, samples);
    for (int s = 0; s < samples; ++s) {
        float v = amplitude * std::sin(2.0f * juce::MathConstants<float>::pi * 440.0f * static_cast<float>(s) / 44100.0f);
        buf.setSample(0, s, v);
        buf.setSample(1, s, v);
    }
    return buf;
}

Track makeCompressorTrack(const std::string& id, const std::string& name) {
    Track t;
    t.id = id;
    t.name = name;
    t.type = TrackType::Audio;
    InsertEffect comp;
    comp.id = "comp_" + id;
    comp.type = EffectType::Compressor;
    t.inserts.push_back(comp);
    return t;
}

} // namespace

// ---------------------------------------------------------------------------
// Rule 1 -- the six commands reach the engine at the moment they execute.
// ---------------------------------------------------------------------------

TEST_CASE("F33c s3: Sum to Mono reaches the engine without a project load", "[f33c_sitting3][master][command]") {
    ProjectState project;
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    UndoStack stack;

    REQUIRE_FALSE(engine.isMasterMono());
    REQUIRE(stack.executeCommand(std::make_unique<SetMonitorMonoCommand>(engine, true), project));
    REQUIRE(project.masterMono);
    // The question that was never asked. Nothing has been synced or reloaded.
    REQUIRE(engine.isMasterMono());

    REQUIRE(undoAndSync(stack, project, engine));
    REQUIRE_FALSE(project.masterMono);
    REQUIRE_FALSE(engine.isMasterMono());
}

TEST_CASE("F33c s3: Reset Clip clears the latch, and undo puts the warning back", "[f33c_sitting3][master][command]") {
    ProjectState project;
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    UndoStack stack;

    engine.setMasterClippedForUndo(true);
    REQUIRE(engine.hasMasterClipped());

    // This command's execute() used to be `return true;`. Pressing Reset Clip
    // cleared nothing at all.
    ResetMasterClipCommand cmd(engine);
    REQUIRE(cmd.execute(project));
    REQUIRE_FALSE(engine.hasMasterClipped());

    REQUIRE(cmd.undo(project));
    REQUIRE(engine.hasMasterClipped());
}

TEST_CASE("F33c s3: importing a reference track loads the audio into the engine", "[f33c_sitting3][master][reference]") {
    ScopedTempFolder temp("tocco_f33c_s3_import_");
    juce::File source = temp.dir.getChildFile("reference.wav");
    writeStereoWav(source, makeSine(0.25f, 0.5));

    ProjectState project;
    project.sandboxProjectRoot = temp.dir.getFullPathName().toStdString();
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    UndoStack stack;

    REQUIRE(engine.getReferenceTrackBuffer().getNumSamples() == 0);
    REQUIRE(stack.executeCommand(
        std::make_unique<ImportReferenceTrackCommand>(engine, source.getFullPathName().toStdString()), project));

    // The file used to be copied into the project folder and then never opened,
    // so Reference A/B compared the mix against silence.
    REQUIRE(engine.getReferenceTrackBuffer().getNumSamples() > 0);
    // LOADING IS NOT LISTENING. The import used to switch A/B on for you, which
    // -- once the flag reached the engine -- replaced the mix with the reference
    // the instant the file loaded, out of a stopped transport. Sowily met exactly
    // that: "I loaded it and it started playing... how can I stop it, too?"
    REQUIRE_FALSE(engine.isReferenceTrackActive());
    REQUIRE_FALSE(project.referenceTrackActive);

    REQUIRE(undoAndSync(stack, project, engine));
    REQUIRE(project.referenceTrackPath.empty());
    REQUIRE(engine.getReferenceTrackBuffer().getNumSamples() == 0);
    REQUIRE_FALSE(engine.isReferenceTrackActive());
}

TEST_CASE("F33c s3: Reference A/B and reference gain reach the engine", "[f33c_sitting3][master][reference]") {
    ProjectState project;
    project.referenceTrackGainDb = -3.0f;
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    engine.setReferenceTrackGainDb(-3.0f);
    UndoStack stack;

    REQUIRE(stack.executeCommand(std::make_unique<SetReferenceTrackActiveCommand>(engine, true), project));
    REQUIRE(engine.isReferenceTrackActive());

    REQUIRE(stack.executeCommand(std::make_unique<SetReferenceTrackGainCommand>(engine, 4.5f), project));
    REQUIRE(engine.getReferenceTrackGainDb() == Approx(4.5f));

    // The old undo restored 0 dB rather than the gain that was there, so undoing
    // a trim threw away a level the user had already set.
    REQUIRE(undoAndSync(stack, project, engine));
    REQUIRE(project.referenceTrackGainDb == Approx(-3.0f));
    REQUIRE(engine.getReferenceTrackGainDb() == Approx(-3.0f));

    REQUIRE(undoAndSync(stack, project, engine));
    REQUIRE_FALSE(engine.isReferenceTrackActive());
}

// ---------------------------------------------------------------------------
// The reference is heard where the playhead is, and only while it is moving.
// Both of these were found by Sowily inside a minute of using the feature.
// ---------------------------------------------------------------------------

TEST_CASE("F33c s3: the reference plays the point in the song the playhead is on", "[f33c_sitting3][master][reference][rule25]") {
    ScopedTempFolder temp("tocco_f33c_s3_align_");

    // A reference where every second holds a different, recognisable value:
    // second k reads (k+1)/20. Ten seconds, so ten distinct plateaus. Whatever
    // comes out of the speakers therefore NAMES the second it came from.
    const int seconds = 10;
    juce::AudioBuffer<float> marked(2, 44100 * seconds);
    for (int k = 0; k < seconds; ++k) {
        float value = static_cast<float>(k + 1) / 20.0f;
        for (int s = 0; s < 44100; ++s) {
            marked.setSample(0, k * 44100 + s, value);
            marked.setSample(1, k * 44100 + s, value);
        }
    }
    juce::File refFile = temp.dir.getChildFile("marked_seconds.wav");
    writeStereoWav(refFile, marked);

    ProjectState project;
    project.bpm = 120.0;                 // so one beat is exactly half a second
    project.sandboxProjectRoot = temp.dir.getFullPathName().toStdString();
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    engine.prepareToPlay(44100.0, 512);
    engine.syncProjectGlobalState(project);
    UndoStack stack;

    REQUIRE(stack.executeCommand(
        std::make_unique<ImportReferenceTrackCommand>(engine, refFile.getFullPathName().toStdString()), project));
    REQUIRE(stack.executeCommand(std::make_unique<SetReferenceTrackActiveCommand>(engine, true), project));

    // At 120 BPM a beat is 0.5 s, so beat 8 is 4.0 s into the song -- which is
    // inside second 4, whose value is 5/20 = 0.25. Both numbers are worked out
    // from the fixture and the tempo by hand; neither is read back from the
    // engine's own position arithmetic.
    engine.setPlaying(true);
    engine.setPlayheadBeats(8.0);

    juce::AudioBuffer<float> in(2, 512);
    in.clear();
    juce::AudioBuffer<float> out(2, 512);
    juce::MidiBuffer midi;
    engine.processBlock(in, out, midi);

    REQUIRE(out.getSample(0, 0) == Approx(0.25f).margin(0.01f));

    // And a different place in the song gives a different second: beat 2 is
    // 1.0 s, inside second 1, whose value is 2/20 = 0.10.
    engine.setPlayheadBeats(2.0);
    juce::AudioBuffer<float> out2(2, 512);
    engine.processBlock(in, out2, midi);
    REQUIRE(out2.getSample(0, 0) == Approx(0.10f).margin(0.01f));
}

TEST_CASE("F33c s3: a 48 kHz reference on a 44.1 kHz engine lands in the right second", "[f33c_sitting3][master][reference][rule25]") {
    // SOWILY'S OWN FILES ARE THIS CASE. His mix and his Mixea master are both
    // 48 kHz; the engine here runs at 44.1 kHz. Index a 48 kHz file one sample
    // per 44.1 kHz output sample and it plays ~8 % slow AND reads ~8 % adrift --
    // about twenty-five seconds out by the five-minute mark of a real song. A
    // test written only at 44.1 kHz cannot see any of that.
    ScopedTempFolder temp("tocco_f33c_s3_rate_");

    const int seconds = 10;
    const double refRate = 48000.0;
    juce::AudioBuffer<float> marked(2, static_cast<int>(refRate) * seconds);
    for (int k = 0; k < seconds; ++k) {
        float value = static_cast<float>(k + 1) / 20.0f;
        for (int s = 0; s < static_cast<int>(refRate); ++s) {
            marked.setSample(0, k * static_cast<int>(refRate) + s, value);
            marked.setSample(1, k * static_cast<int>(refRate) + s, value);
        }
    }
    juce::File refFile = temp.dir.getChildFile("marked_48k.wav");
    writeStereoWav(refFile, marked, refRate);

    ProjectState project;
    project.bpm = 120.0;
    project.sandboxProjectRoot = temp.dir.getFullPathName().toStdString();
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    engine.prepareToPlay(44100.0, 512);      // deliberately NOT the file's rate
    engine.syncProjectGlobalState(project);
    UndoStack stack;

    REQUIRE(stack.executeCommand(
        std::make_unique<ImportReferenceTrackCommand>(engine, refFile.getFullPathName().toStdString()), project));
    REQUIRE(stack.executeCommand(std::make_unique<SetReferenceTrackActiveCommand>(engine, true), project));
    engine.setPlaying(true);

    juce::AudioBuffer<float> in(2, 512);
    in.clear();
    juce::MidiBuffer midi;

    // Beat 16 at 120 BPM is 8.0 s of SONG time, which must be second 8 of the
    // reference whatever rate it was recorded at: value 9/20 = 0.45. Indexed by
    // the engine's rate instead it would read 8.0 * 44100 = 352800 samples in,
    // which is 7.35 s into a 48 kHz file -- second 7, value 0.40. The two
    // numbers differ, which is the point of choosing this beat.
    engine.setPlayheadBeats(16.0);
    juce::AudioBuffer<float> out(2, 512);
    engine.processBlock(in, out, midi);
    REQUIRE(out.getSample(0, 0) == Approx(0.45f).margin(0.01f));

    // And the pitch: stepping one reference sample per output sample would make
    // 512 output samples cover 512 reference samples. At 48/44.1 they must cover
    // 557, so a block that starts 60 samples before a plateau boundary crosses
    // it here and would not otherwise. Beat 5.9994 lands ~50 output samples
    // before the 3 s boundary (value 0.15 -> 0.20).
    engine.setPlayheadBeats(6.0 - (50.0 * 2.0 / 44100.0));
    juce::AudioBuffer<float> edge(2, 512);
    engine.processBlock(in, edge, midi);
    REQUIRE(edge.getSample(0, 0) == Approx(0.15f).margin(0.01f));
    REQUIRE(edge.getSample(0, 511) == Approx(0.20f).margin(0.01f));
}

TEST_CASE("F33c s3: a reference is silent while the transport is stopped", "[f33c_sitting3][master][reference]") {
    ScopedTempFolder temp("tocco_f33c_s3_stopped_");
    juce::File refFile = temp.dir.getChildFile("loud.wav");
    writeStereoWav(refFile, makeSine(0.5f, 1.0));

    ProjectState project;
    project.sandboxProjectRoot = temp.dir.getFullPathName().toStdString();
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    engine.prepareToPlay(44100.0, 512);
    UndoStack stack;

    REQUIRE(stack.executeCommand(
        std::make_unique<ImportReferenceTrackCommand>(engine, refFile.getFullPathName().toStdString()), project));
    REQUIRE(stack.executeCommand(std::make_unique<SetReferenceTrackActiveCommand>(engine, true), project));

    // Transport stopped. The reference used to play anyway, out of a stopped
    // window, with Ref A/B the only way to silence it.
    engine.setPlaying(false);
    juce::AudioBuffer<float> in(2, 512);
    in.clear();
    juce::AudioBuffer<float> out(2, 512);
    juce::MidiBuffer midi;
    engine.processBlock(in, out, midi);
    REQUIRE(out.getMagnitude(0, 512) == Approx(0.0f).margin(0.0001f));

    // Press play and the same reference is audible, so the silence above is the
    // transport gate and not a reference that failed to load.
    engine.setPlaying(true);
    engine.setPlayheadBeats(0.0);
    juce::AudioBuffer<float> playing(2, 512);
    engine.processBlock(in, playing, midi);
    REQUIRE(playing.getMagnitude(0, 512) > 0.1f);
}

// ---------------------------------------------------------------------------
// Rule 3 -- Match LUFS does the arithmetic (Rule 25).
// ---------------------------------------------------------------------------

TEST_CASE("F33c s3: Match LUFS lifts a reference built 6 dB quieter than the mix", "[f33c_sitting3][master][reference][rule25]") {
    ScopedTempFolder temp("tocco_f33c_s3_match_");

    juce::File mixSource = temp.dir.getChildFile("mix_source.wav");
    writeStereoWav(mixSource, makeSine(0.5f, 3.0));

    ProjectState project;
    project.bpm = 120.0;
    project.masterVolumeDb = 0.0f;
    project.sandboxProjectRoot = temp.dir.getFullPathName().toStdString();

    Track track;
    track.id = "trk_mix";
    track.name = "Mix";
    track.type = TrackType::Audio;
    track.volumeDb = 0.0f;
    Region region;
    region.id = "rgn_mix";
    region.type = RegionType::Audio;
    region.name = "Sine";
    region.startBeat = 0.0;
    region.lengthBeats = 4.0;
    region.fileReference = mixSource.getFullPathName().toStdString();
    track.regions.push_back(region);
    project.tracks.push_back(track);

    // The mix as the program itself renders it. A silent render would satisfy
    // any ratio, so it is asserted to be audible before it is used for anything.
    RenderRangeToBufferCommand mixRender(0.0, 4.0, 44100);
    REQUIRE(mixRender.execute(project));
    REQUIRE(mixRender.getPeakMagnitude() > 0.01f);

    // The reference IS that mix at half the amplitude: 20*log10(2) = 6.02 dB
    // quieter, by construction and by nothing the engine computed.
    juce::AudioBuffer<float> quieter;
    quieter.makeCopyOf(mixRender.getBuffer());
    quieter.applyGain(0.5f);
    juce::File referenceFile = temp.dir.getChildFile("reference_half.wav");
    writeStereoWav(referenceFile, quieter);

    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    UndoStack stack;
    REQUIRE(stack.executeCommand(
        std::make_unique<ImportReferenceTrackCommand>(engine, referenceFile.getFullPathName().toStdString()), project));

    project.referenceTrackGainDb = 0.0f;
    engine.setReferenceTrackGainDb(0.0f);

    // This command used to set referenceTrackMatched = true and return, and it
    // threw away both of the beat bounds it was handed.
    REQUIRE(stack.executeCommand(std::make_unique<MatchReferenceLoudnessCommand>(engine, 0.0, 4.0), project));
    REQUIRE(project.referenceTrackMatched);

    const float expectedLiftDb = 6.02f;   // 20*log10(2), worked out by hand
    REQUIRE(project.referenceTrackGainDb == Approx(expectedLiftDb).margin(0.5f));
    REQUIRE(engine.getReferenceTrackGainDb() == Approx(expectedLiftDb).margin(0.5f));

    // The button says what it did. Pressing Match LUFS used to produce no
    // visible change of any kind, which is how sitting 2's human gate ended in
    // "I have no idea if it worked" -- a result nobody can see is not a result.
    std::string said = stack.getLastResultMessage();
    REQUIRE(said.find("matched") != std::string::npos);
    REQUIRE(said.find("dB") != std::string::npos);
    // And the sentence must not lie about the number: it carries the gain the
    // project actually holds, to one decimal place, whatever that turned out to
    // be. This compares the message against the STATE, not against the formula.
    char asShown[16];
    std::snprintf(asShown, sizeof(asShown), "%+.1f", static_cast<double>(project.referenceTrackGainDb));
    REQUIRE(said.find(asShown) != std::string::npos);

    REQUIRE(undoAndSync(stack, project, engine));
    REQUIRE(project.referenceTrackGainDb == Approx(0.0f).margin(0.001f));
    REQUIRE_FALSE(project.referenceTrackMatched);
}

TEST_CASE("F33c s3: Match LUFS refuses when there is nothing to match against", "[f33c_sitting3][master][reference]") {
    ProjectState project;
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    UndoStack stack;

    // No reference is loaded. Reporting success here is what made this a light:
    // the button said it had matched a loudness it had never measured.
    REQUIRE_FALSE(stack.executeCommand(std::make_unique<MatchReferenceLoudnessCommand>(engine, 0.0, 4.0), project));
    REQUIRE_FALSE(project.referenceTrackMatched);
    REQUIRE(stack.getLastErrorMsg().find("reference") != std::string::npos);
}

// ---------------------------------------------------------------------------
// Rule 2 -- the agent's dim door goes through the command that works.
// ---------------------------------------------------------------------------

TEST_CASE("F33c s3: an agent dimming the monitor reaches the engine", "[f33c_sitting3][master][mcp]") {
    // set_monitor_dim built SetMonitorDimCommand, a second dim command that
    // wrote the field and told the engine nothing, while the Dim button used
    // SetMasterDimCommand and worked. The shell is deleted; this case is what
    // says the agent's door still opens, and opens onto the engine.
    ProjectState project;
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    UndoStack stack;
    ShadowStateBuffer shadow;
    McpServer server(project, engine, stack, shadow, true);

    server.processLine(R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":)"
                       R"({"name":"set_monitor_dim","arguments":{"dimmed":true}}})");
    REQUIRE(project.masterDimmed);
    REQUIRE(engine.isMasterDimmed());

    server.processLine(R"({"jsonrpc":"2.0","id":2,"method":"tools/call","params":)"
                       R"({"name":"set_monitor_mono","arguments":{"mono":true}}})");
    REQUIRE(project.masterMono);
    REQUIRE(engine.isMasterMono());
}

// ---------------------------------------------------------------------------
// Rule 5 -- a sidechain loop is refused by the names of the tracks in it.
// ---------------------------------------------------------------------------

TEST_CASE("F33c s3: a three-track sidechain loop is refused, naming every track in it", "[f33c_sitting3][sidechain][cycle]") {
    ProjectState project;
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    UndoStack stack;

    project.tracks.push_back(makeCompressorTrack("trk_a", "Vocal"));
    project.tracks.push_back(makeCompressorTrack("trk_b", "Bass"));
    project.tracks.push_back(makeCompressorTrack("trk_c", "Drums"));

    // Vocal listens to Bass, Bass listens to Drums. Neither is a loop.
    REQUIRE(stack.executeCommand(std::make_unique<SetSidechainSourceCommand>(engine, "trk_a", 0, "trk_b"), project));
    REQUIRE(stack.executeCommand(std::make_unique<SetSidechainSourceCommand>(engine, "trk_b", 0, "trk_c"), project));

    // Drums listening to Vocal closes it: Drums -> Vocal -> Bass -> Drums.
    // A check that only compared two tracks would accept this one.
    REQUIRE_FALSE(stack.executeCommand(std::make_unique<SetSidechainSourceCommand>(engine, "trk_c", 0, "trk_a"), project));
    std::string err = stack.getLastErrorMsg();
    REQUIRE(err.find("Sidechain cycle detected") != std::string::npos);
    REQUIRE(err.find("Vocal") != std::string::npos);
    REQUIRE(err.find("Bass") != std::string::npos);
    REQUIRE(err.find("Drums") != std::string::npos);
    REQUIRE(project.tracks[2].inserts[0].sidechainTrackId.empty());
}

TEST_CASE("F33c s3: a track cannot be its own sidechain source", "[f33c_sitting3][sidechain][cycle]") {
    ProjectState project;
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    UndoStack stack;
    project.tracks.push_back(makeCompressorTrack("trk_a", "Vocal"));

    REQUIRE_FALSE(stack.executeCommand(std::make_unique<SetSidechainSourceCommand>(engine, "trk_a", 0, "trk_a"), project));
    REQUIRE(stack.getLastErrorMsg().find("Vocal") != std::string::npos);
    REQUIRE(project.tracks[0].inserts[0].sidechainTrackId.empty());
}

TEST_CASE("F33c s3: undoing a sidechain puts back the source that was there", "[f33c_sitting3][sidechain][undo]") {
    ProjectState project;
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    UndoStack stack;

    project.tracks.push_back(makeCompressorTrack("trk_a", "Vocal"));
    project.tracks.push_back(makeCompressorTrack("trk_b", "Bass"));
    project.tracks.push_back(makeCompressorTrack("trk_c", "Drums"));

    REQUIRE(stack.executeCommand(std::make_unique<SetSidechainSourceCommand>(engine, "trk_a", 0, "trk_b"), project));
    REQUIRE(stack.executeCommand(std::make_unique<SetSidechainSourceCommand>(engine, "trk_a", 0, "trk_c"), project));
    REQUIRE(project.tracks[0].inserts[0].sidechainTrackId == "trk_c");

    // undo() was `return true;` -- it restored nothing and said it had.
    REQUIRE(undoAndSync(stack, project, engine));
    REQUIRE(project.tracks[0].inserts[0].sidechainTrackId == "trk_b");
    REQUIRE(undoAndSync(stack, project, engine));
    REQUIRE(project.tracks[0].inserts[0].sidechainTrackId.empty());
}

// ---------------------------------------------------------------------------
// Rule 4 -- the EQ display's mapping, its grab test and its limits (Rule 25).
// ---------------------------------------------------------------------------

TEST_CASE("F33c s3: the EQ display means what its edges say", "[f33c_sitting3][master][eq][rule25]") {
    const float width = 400.0f;
    const float height = 200.0f;

    // 20 Hz to 20 kHz logarithmically: the middle of the width is the geometric
    // mean of the two edges, sqrt(20 * 20000) = 632.46 Hz. A linear mapping
    // would put 10010 Hz there.
    REQUIRE(eqFrequencyForX(width * 0.5f, width) == Approx(632.4555f).epsilon(0.001));
    REQUIRE(eqFrequencyForX(0.0f, width) == Approx(20.0f).epsilon(0.001));
    REQUIRE(eqFrequencyForX(width, width) == Approx(20000.0f).epsilon(0.001));

    // +24 dB at the top, -24 dB at the bottom, linearly: a quarter of the way
    // down from the top is +12 dB, and the middle is 0 dB.
    REQUIRE(eqGainDbForY(height * 0.25f, height) == Approx(12.0f).margin(0.001));
    REQUIRE(eqGainDbForY(height * 0.5f, height) == Approx(0.0f).margin(0.001));
    REQUIRE(eqGainDbForY(height, height) == Approx(-24.0f).margin(0.001));

    // What is drawn and what is grabbed must be the same point, or the handle
    // sits somewhere the mouse cannot reach it.
    REQUIRE(eqFrequencyForX(eqXForFrequency(1000.0f, width), width) == Approx(1000.0f).epsilon(0.001));
    REQUIRE(eqGainDbForY(eqYForGainDb(-6.0f, height), height) == Approx(-6.0f).margin(0.001));
}

TEST_CASE("F33c s3: a click finds the node it is on and nothing else", "[f33c_sitting3][master][eq]") {
    const float width = 400.0f;
    const float height = 200.0f;
    const float peakFreq = 1000.0f;
    const float peakGain = 6.0f;
    const float hpFreq = 80.0f;

    float peakX = eqXForFrequency(peakFreq, width);
    float peakY = eqYForGainDb(peakGain, height);
    REQUIRE(eqNodeAtPoint(peakFreq, peakGain, hpFreq, peakX, peakY, width, height) == EqDragNode::Peak);

    float hpX = eqXForFrequency(hpFreq, width);
    REQUIRE(eqNodeAtPoint(peakFreq, peakGain, hpFreq, hpX, height * 0.5f, width, height) == EqDragNode::HighPass);

    // Well away from both: a click on empty display grabs nothing, so a stray
    // click cannot silently rewrite an EQ setting.
    REQUIRE(eqNodeAtPoint(peakFreq, peakGain, hpFreq, width - 5.0f, 5.0f, width, height) == EqDragNode::None);
}

TEST_CASE("F33c s3: a dragged node stops where its own parameter stops", "[f33c_sitting3][master][eq]") {
    const float width = 400.0f;

    // Dragged to the right-hand edge, the display says 20 kHz. The peak band
    // goes that far; the high-pass corner declares a maximum of 1 kHz, and a
    // node that ran past it would have its value refused on release and snap
    // back with nothing said.
    float atRightEdge = eqFrequencyForX(width, width);
    REQUIRE(eqClampToParamRange("peak_freq", atRightEdge) == Approx(20000.0f).epsilon(0.001));
    REQUIRE(eqClampToParamRange("hp_freq", atRightEdge) == Approx(1000.0f).epsilon(0.001));

    // And the gain axis: the display and the parameter agree at +/-24 dB, so a
    // node dragged off the top clamps to the top rather than to nothing.
    REQUIRE(eqClampToParamRange("peak_gain", 99.0f) == Approx(24.0f).margin(0.001));
    REQUIRE(eqClampToParamRange("peak_gain", -99.0f) == Approx(-24.0f).margin(0.001));
}
