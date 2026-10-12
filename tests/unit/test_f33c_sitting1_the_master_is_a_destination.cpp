/*
==============================================================================
    test_f33c_sitting1_the_master_is_a_destination.cpp
    Milestone F33c Sitting 1 -- a master strip that exists.

    WHAT THIS FILE COSTS (Rule 28). It writes one 4-second .wav to the temp
    folder and renders it offline three times in the first case, in 512-sample
    blocks. It constructs AudioEngines through TestFixtures::makeEngine() (heap,
    never the stack) and one headless McpServer. No MainComponent, no plugin
    scan, no corpus. Measured cost is in the sitting notes beside this file.

    THE NUMBERS, READ OFF THE REQUIREMENT (Rule 25).

      A limiter's ceiling is a promise about the loudest sample that may leave
      the master. Set it to -6 dBFS and the render must peak at or below

          10^(-6/20) = 0.501187

      That is arithmetic on the ceiling the user typed. It is never read back
      from the DSP, so the assertion still knows the right answer on the day the
      limiter is wrong. The dry render is asserted to EXCEED it first, because
      otherwise a render of silence would pass the wet assertion too.

      The preset case takes its expected values out of
      assets/channel_strips/master_gentle_glue.json, read here with juce::JSON
      rather than through the production parser, so what is asserted is "the
      master chain is what the FILE says" and not "the parser agrees with
      itself".

    WHAT MAKES IT GO RED. Delete the master branch of resolveInsertChain
    (state/CommandVocabulary.h) and AddMasterInsertCommand refuses again, as it
    did for two milestones -- every case below fails at its first REQUIRE. That
    was done once by hand; the reading is in the sitting notes.
==============================================================================
*/

#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>
#include <state/StateModels.h>
#include <state/CommandVocabulary.h>
#include <state/UndoStack.h>
#include <engine/AudioEngine.h>
#include <engine/OfflineRenderService.h>
#include <agent/McpServer.h>
#include <shadow/ShadowState.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <cmath>

#include "TestFixtures.h"

using namespace MusiqueBox;
using Catch::Approx;

namespace {

constexpr int kSampleRate = 44100;

/** 10^(dB/20), written out here rather than borrowed from the engine, so the
    expected peak is arithmetic on the ceiling the user asked for. */
float dbToGain(float db) { return std::pow(10.0f, db / 20.0f); }

/** A full-scale 220 Hz tone: it peaks at 1.0, which is 0 dBFS, so a master
    limiter set to -6 dBFS has something to do. */
std::string writeFullScaleTone(const juce::File& dir) {
    juce::File wav = dir.getChildFile("f33c_s1_source.wav");
    const int numSamples = 4 * kSampleRate;

    juce::WavAudioFormat wavFormat;
    std::unique_ptr<juce::AudioFormatWriter> writer(wavFormat.createWriterFor(
        new juce::FileOutputStream(wav), kSampleRate, 1, 16, {}, 0));
    REQUIRE(writer != nullptr);

    juce::AudioBuffer<float> buf(1, numSamples);
    for (int s = 0; s < numSamples; ++s) {
        buf.setSample(0, s, std::sin(2.0f * juce::MathConstants<float>::pi * 220.0f
                                     * static_cast<float>(s) / kSampleRate));
    }
    writer->writeFromAudioSampleBuffer(buf, 0, numSamples);
    writer.reset();
    return wav.getFullPathName().toStdString();
}

/** Eight beats of that tone at 120 BPM, in a project folder, and nothing else. */
ProjectState makeToneProject(const std::string& wavPath) {
    ProjectState project;
    project.bpm = 120.0;
    project.projectFilePath = juce::File(juce::String(wavPath)).getParentDirectory()
                                  .getChildFile("f33c_s1.tocco").getFullPathName().toStdString();

    Track track;
    track.id = "trk_1";
    track.name = "Tone";
    track.type = TrackType::Audio;
    track.volumeDb = 0.0f;

    Region region;
    region.id = "rgn_1";
    region.type = RegionType::Audio;
    region.name = "Tone Region";
    region.startBeat = 0.0;
    region.lengthBeats = 8.0;
    region.fileReference = wavPath;

    Take take;
    take.takeId = "take_1";
    take.fileReference = wavPath;
    region.takes.push_back(take);
    region.activeTakeId = "take_1";

    track.regions.push_back(region);
    project.tracks.push_back(track);
    return project;
}

InsertEffect makeLimiter(float ceilingDb) {
    InsertEffect fx;
    fx.type = EffectType::Limiter;
    fx.limiterCeiling = ceilingDb;
    fx.limiterRelease = 100.0f;
    fx.parameters["ceiling"] = ceilingDb;
    fx.parameters["release"] = 100.0f;
    return fx;
}

/** The repository's own copy of the preset, found the way the program finds it. */
juce::var readGentleGluePreset(const ProjectState& project) {
    juce::File f = resolveChannelStripPresetFile(project, "master_gentle_glue");
    REQUIRE(f.existsAsFile());
    return juce::JSON::parse(f);
}

} // namespace

TEST_CASE("F33c s1: the limiter Sowily puts on the master is in the render",
          "[f33c][f33c_sitting1][master]") {
    // The whole milestone in one assertion. AddMasterInsertCommand delegates to
    // AddInsertEffectCommand with the track id "master", and until this sitting
    // findTrack returned null for it -- so the command refused every call it was
    // ever given, from the mixer and from an agent alike.
    juce::File tempDir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                             .getChildFile("ToccoTest_F33c_Sitting1");
    if (tempDir.exists()) tempDir.deleteRecursively();
    tempDir.createDirectory();

    const std::string wavPath = writeFullScaleTone(tempDir);
    ProjectState project = makeToneProject(wavPath);

    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    UndoStack stack;

    OfflineRenderParams params;
    params.startBeat = 0.0;
    params.endBeat = 8.0;
    params.sampleRate = kSampleRate;

    // Establish that this source really is louder than the ceiling. Without it,
    // the assertion below would also pass on a render of silence.
    OfflineRenderResult dry = OfflineRenderService::renderToBuffer(project, params);
    REQUIRE(dry.success);
    REQUIRE(dry.peakMagnitude > dbToGain(-6.0f));

    const bool added = stack.executeCommand(
        std::make_unique<AddMasterInsertCommand>(engine, makeLimiter(-6.0f)), project);
    REQUIRE(added);
    REQUIRE(project.masterInserts.size() == 1);
    // The id came from the project's counter, not from a hand-written string.
    REQUIRE(project.masterInserts[0].id.rfind("fx_", 0) == 0);

    OfflineRenderResult wet = OfflineRenderService::renderToBuffer(project, params);
    REQUIRE(wet.success);
    REQUIRE(wet.peakMagnitude <= dbToGain(-6.0f) + 1.0e-4f);

    // And it comes off again in one undo, and the render is loud once more.
    REQUIRE(stack.undo(project));
    REQUIRE(project.masterInserts.empty());
    OfflineRenderResult undone = OfflineRenderService::renderToBuffer(project, params);
    REQUIRE(undone.success);
    REQUIRE(undone.peakMagnitude > dbToGain(-6.0f));
}

TEST_CASE("F33c s1: applying master_gentle_glue puts the effects the file declares on the master",
          "[f33c][f33c_sitting1][preset]") {
    // The preset has been on disk since F23. ApplyMasterPresetCommand used to be
    // two lines that set a string; it opened no file and touched no inserts.
    ProjectState project;
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    UndoStack stack;

    // Something already on the master, so undo has to restore a chain rather
    // than nothing. The old undo called clear() and would have deleted this.
    InsertEffect handBuilt = makeLimiter(-1.0f);
    handBuilt.id = "fx_hand_built";
    project.masterInserts.push_back(handBuilt);

    REQUIRE(stack.executeCommand(
        std::make_unique<ApplyMasterPresetCommand>(engine, "master_gentle_glue"), project));

    // Expected values come out of the JSON file, read independently of the
    // production parser (Rule 25).
    juce::var preset = readGentleGluePreset(project);
    auto* presetObj = preset.getDynamicObject();
    REQUIRE(presetObj != nullptr);
    auto* declared = presetObj->getProperty("inserts").getArray();
    REQUIRE(declared != nullptr);

    REQUIRE(project.masterInserts.size() == static_cast<size_t>(declared->size()));
    REQUIRE(project.activeMasterPreset
            == presetObj->getProperty("name").toString().toStdString());

    for (int i = 0; i < declared->size(); ++i) {
        auto* entry = declared->getReference(i).getDynamicObject();
        REQUIRE(entry != nullptr);
        const auto& applied = project.masterInserts[static_cast<size_t>(i)];
        const juce::String type = entry->getProperty("type").toString();
        if (type == "Compressor") {
            REQUIRE(applied.type == EffectType::Compressor);
            REQUIRE(applied.compThresholdDb
                    == Approx(static_cast<float>(entry->getProperty("compThresholdDb"))));
            REQUIRE(applied.compRatio
                    == Approx(static_cast<float>(entry->getProperty("compRatio"))));
        } else if (type == "Limiter") {
            REQUIRE(applied.type == EffectType::Limiter);
            REQUIRE(applied.limiterCeiling
                    == Approx(static_cast<float>(entry->getProperty("limiterCeiling"))));
        } else {
            FAIL("master_gentle_glue.json declares an effect this test does not check: "
                 + type.toStdString());
        }
    }

    // Undo restores the chain that was there, not an empty one.
    REQUIRE(stack.undo(project));
    REQUIRE(project.masterInserts.size() == 1);
    REQUIRE(project.masterInserts[0].id == "fx_hand_built");
    REQUIRE(project.activeMasterPreset.empty());
}

TEST_CASE("F33c s1: the master and a track are two chains, and an id belongs to one of them",
          "[f33c][f33c_sitting1][master]") {
    ProjectState project;
    Track track;
    track.id = "trk_1";
    track.name = "Vocals";
    track.type = TrackType::Audio;
    project.tracks.push_back(track);

    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    UndoStack stack;

    InsertEffect onTrack;
    onTrack.type = EffectType::EQ;
    REQUIRE(stack.executeCommand(
        std::make_unique<AddInsertEffectCommand>(engine, "trk_1", onTrack), project));
    REQUIRE(stack.executeCommand(
        std::make_unique<AddMasterInsertCommand>(engine, makeLimiter(-0.3f)), project));

    REQUIRE(project.tracks[0].inserts.size() == 1);
    REQUIRE(project.masterInserts.size() == 1);
    // Rule 2: one counter, so the two chains cannot mint the same id.
    REQUIRE(project.tracks[0].inserts[0].id != project.masterInserts[0].id);

    // "Master" reaches the same place as "master": one function decides it.
    REQUIRE(resolveInsertChain(project, "Master") == &project.masterInserts);
    REQUIRE(resolveInsertChain(project, "trk_1") == &project.tracks[0].inserts);
    REQUIRE(resolveInsertChain(project, "trk_nope") == nullptr);

    // Removing the master's insert leaves the track's alone.
    REQUIRE(stack.executeCommand(std::make_unique<RemoveInsertEffectCommand>(
        engine, "master", project.masterInserts[0].id), project));
    REQUIRE(project.masterInserts.empty());
    REQUIRE(project.tracks[0].inserts.size() == 1);
}

TEST_CASE("F33c s1: the master refuses a VST by name rather than swallowing it",
          "[f33c][f33c_sitting1][master]") {
    // processMasterInserts skips every insert whose type is VstPlugin, and
    // syncHostedPlugins hosts plugins per TRACK. A VST accepted onto the master
    // would be listed in the mixer, saved into the file, and process not one
    // sample. The refusal says so instead.
    ProjectState project;
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;

    InsertEffect vst;
    vst.type = EffectType::VstPlugin;
    vst.pluginName = "Some Limiter";
    // A path that does not exist, built from the temp folder rather than typed,
    // so the refusal below is about the master and not about this machine.
    vst.pluginPath = juce::File::getSpecialLocation(juce::File::tempDirectory)
                         .getChildFile("f33c_no_such_plugin.vst3").getFullPathName().toStdString();

    AddMasterInsertCommand cmd(engine, vst);
    REQUIRE_FALSE(cmd.execute(project));
    REQUIRE(project.masterInserts.empty());
    REQUIRE(cmd.getErrorMessage().find("VST") != std::string::npos);
    REQUIRE(cmd.getErrorMessage().find("master") != std::string::npos);
}

TEST_CASE("F33c s1: the agent reaches the master through one tool, not two",
          "[f33c][f33c_sitting1][mcp]") {
    // add_master_insert was registered TWICE. Dispatch is first-match-wins and
    // arguments are validated against whichever registration matched, so a call
    // written against the second schema -- the one requiring plugin_name -- was
    // refused with "Missing required argument" and could never run.
    ProjectState project;
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    UndoStack stack;
    ShadowStateBuffer shadow;
    McpServer server(project, engine, stack, shadow, true);

    server.processLine(R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":)"
                       R"({"name":"add_master_insert","arguments":{"effect_type":"Limiter"}}})");
    REQUIRE(project.masterInserts.size() == 1);
    REQUIRE(project.masterInserts[0].type == EffectType::Limiter);

    // The spelling the deleted registration asked for reaches the same tool now.
    server.processLine(R"({"jsonrpc":"2.0","id":2,"method":"tools/call","params":)"
                       R"({"name":"add_master_insert","arguments":{"plugin_name":"Compressor"}}})");
    REQUIRE(project.masterInserts.size() == 2);
    REQUIRE(project.masterInserts[1].type == EffectType::Compressor);

    // A name that is not an effect is refused, not guessed at: the parser's
    // fallback for an unrecognised type is Reverb, so a guess would install the
    // wrong effect and report success.
    server.processLine(R"({"jsonrpc":"2.0","id":3,"method":"tools/call","params":)"
                       R"({"name":"add_master_insert","arguments":{"plugin_name":"Fabfilter Pro-L"}}})");
    REQUIRE(project.masterInserts.size() == 2);

    // And the preset an agent could not reach at all before this sitting.
    server.processLine(R"({"jsonrpc":"2.0","id":4,"method":"tools/call","params":)"
                       R"({"name":"apply_master_preset","arguments":{"preset_name":"master_gentle_glue"}}})");
    REQUIRE(project.masterInserts.size() == 2);
    REQUIRE(project.masterInserts[0].type == EffectType::Compressor);
    REQUIRE(project.masterInserts[1].type == EffectType::Limiter);
    REQUIRE_FALSE(project.activeMasterPreset.empty());
}
