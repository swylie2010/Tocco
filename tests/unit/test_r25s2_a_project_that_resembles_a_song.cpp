/*
 * test_r25s2_a_project_that_resembles_a_song.cpp
 * =============================================================================
 * R25 sitting 2 — the Rule 25 proof.
 *
 * WHERE THE EXPECTED VALUE COMES FROM. The rule, not a baseline:
 *
 *     On the audio thread, do not allocate, do not take a lock, and do not
 *     touch the filesystem.
 *
 * The expected number of violations is therefore ZERO. Not "fewer than before",
 * not "no worse than the last measurement" — zero, because that is what the rule
 * says. If this test ever needs a non-zero expectation, the rule has changed.
 *
 * WHY THE FIXTURE LOOKS LIKE THIS. The test it replaces
 * (`test_f32_sitting4_rt_and_corpus.cpp`, deleted by this sitting) ran an engine
 * with no tracks, no regions, no inserts, no plugins, no recording, no cycle and
 * no reference track, and reported clean. Every path that can violate was
 * skipped. A test that cannot see the defect is not a test.
 *
 * So this one arms every branch the spec names as dangerous:
 *   - several tracks, with audio regions that actually render;
 *   - inserts on one track, a hosted plugin on another (so the PDC path runs and
 *     the latency queries walk whatever they walk);
 *   - recording armed with cycle enabled, so pass rollover happens mid-run;
 *   - a reference track loaded;
 *   - a tempo map with a ramp, so tempo lookup is not a constant.
 * =============================================================================
 */

#include <catch2/catch_test_macros.hpp>

#include "RtViolationCapture.h"

#include <engine/AudioEngine.h>
#include <engine/MockPluginSupport.h>
#include <state/StateModels.h>

#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_audio_formats/juce_audio_formats.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <algorithm>
#include <future>
#include <string>
#include <vector>

#include "TestFixtures.h"

using namespace MusiqueBox;

namespace {

/** Blocks to render. Long enough that a cycle of one second rolls over roughly
    ten times, so the recording pass-rollover path is genuinely entered rather
    than merely reachable. */
constexpr int kBlocks = 1000;
constexpr int kBlockSize = 512;
constexpr double kSampleRate = 44100.0;

juce::File tempDir() {
    juce::File dir = juce::File::getCurrentWorkingDirectory().getChildFile("tests").getChildFile("temp");
    if (!dir.exists()) dir.createDirectory();
    return dir;
}

/** A one-second 440 Hz mono WAV. Real audio, because a region pointing at
    nothing renders nothing and skips the path under test. */
juce::File writeSineWav(const juce::String& name) {
    juce::File file = tempDir().getChildFile(name);
    if (file.existsAsFile()) file.deleteFile();

    juce::WavAudioFormat format;
    std::unique_ptr<juce::AudioFormatWriter> writer(
        format.createWriterFor(new juce::FileOutputStream(file), kSampleRate, 1, 16, {}, 0));
    if (writer != nullptr) {
        const int frames = static_cast<int>(kSampleRate);
        juce::AudioBuffer<float> buffer(1, frames);
        float* samples = buffer.getWritePointer(0);
        for (int i = 0; i < frames; ++i) {
            samples[i] = 0.4f * std::sin(2.0f * juce::MathConstants<float>::pi * 440.0f
                                         * (static_cast<float>(i) / static_cast<float>(kSampleRate)));
        }
        writer->writeFromAudioSampleBuffer(buffer, 0, frames);
        writer.reset();
    }
    return file;
}

/** A tempo map that is not a constant: 100 BPM, a ramp to 150 over eight beats,
    then 90. Tempo lookup on the audio path has to do real work against this. */
TempoMap rampingTempoMap() {
    TempoMap map;
    TempoEvent start; start.id = "tm_start"; start.startBeat = 0.0;  start.bpm = 100.0;
    start.curveType = TempoCurveType::Step;
    TempoEvent ramp;  ramp.id  = "tm_ramp";  ramp.startBeat  = 8.0;  ramp.bpm  = 150.0;
    ramp.curveType = TempoCurveType::LinearRamp;
    TempoEvent settle; settle.id = "tm_settle"; settle.startBeat = 16.0; settle.bpm = 90.0;
    settle.curveType = TempoCurveType::Step;
    map.events = { start, ramp, settle };
    return map;
}

/** Everything the spec's fixture list asks for, assembled on the message thread.
    Returns the files it created so the caller can clean them up. */
struct SongFixture {
    std::vector<juce::File> files;
    bool hostedPluginPresent{false};
    /** The base take file. The pass files the cycle rollover creates are named
        after it, so the warranty case below can count them. */
    juce::File takeFile;
};

/** The pass files a cycle rollover created for this take: `<stem>_pass_N.wav`.
    Existence is the only evidence from outside the engine that the rollover
    path actually ran. */
std::vector<juce::File> passFilesFor(const juce::File& take) {
    std::vector<juce::File> found;
    if (take == juce::File()) return found;
    juce::Array<juce::File> matches;
    take.getParentDirectory().findChildFiles(
        matches, juce::File::findFiles, false,
        take.getFileNameWithoutExtension() + "_pass_*" + take.getFileExtension());
    for (const auto& file : matches) found.push_back(file);
    return found;
}

SongFixture buildSongLikeProject(AudioEngine& engine) {
    SongFixture fixture;

    engine.prepareToPlay(kSampleRate, kBlockSize);

    ProjectState project;
    project.bpm = 100.0;
    project.tempoMap = rampingTempoMap();
    project.loopStart = 0.0;
    project.loopEnd = 4.0;          // one second at 100 BPM -> ~11 rollovers
    project.loopActive = true;
    project.metronomeEnabled = true;
    engine.syncProjectGlobalState(project);

    // The reference track: a real file, loaded and switched on.
    juce::File reference = writeSineWav("r25s2_reference.wav");
    fixture.files.push_back(reference);
    engine.loadReferenceTrack(reference.getFullPathName().toStdString());
    engine.setReferenceTrackActive(true);

    // Four tracks. One carries inserts, one carries a hosted plugin, one is
    // armed for recording, one is plain — so no single branch is the only branch.
    AudioEngine::EngineTrackInfo withInserts;
    withInserts.id = "trk_inserts";
    withInserts.type = TrackType::Audio;
    withInserts.meterIndex = 0;
    withInserts.inserts.push_back({"fx_eq", EffectType::EQ, {{"hp_freq", 120.0f}}});
    withInserts.inserts.push_back({"fx_comp", EffectType::Compressor, {{"threshold", -18.0f}}});

    AudioEngine::EngineTrackInfo withPlugin;
    withPlugin.id = "trk_plugin";
    withPlugin.type = TrackType::Audio;
    withPlugin.meterIndex = 1;

    AudioEngine::EngineTrackInfo armed;
    armed.id = "trk_armed";
    armed.type = TrackType::Audio;
    armed.meterIndex = 2;
    armed.isArmed = true;
    armed.inputChannel = 0;

    AudioEngine::EngineTrackInfo plain;
    plain.id = "trk_plain";
    plain.type = TrackType::Audio;
    plain.meterIndex = 3;

    if (MockPlugins::enabled()) {
        MockPlugins::registerAll(engine.mKnownPluginList);
        MockPlugins::setMockPluginLatency("Mock MultiBus EQ", 256);
        InsertEffect hosted;
        hosted.id = "fx_hosted";
        hosted.type = EffectType::VstPlugin;
        hosted.pluginName = "Mock MultiBus EQ";
        hosted.pluginPath = "Mock MultiBus EQ_mock_identifier";
        withPlugin.inserts.push_back(hosted);
        fixture.hostedPluginPresent = true;
    }

    const std::vector<AudioEngine::EngineTrackInfo> tracks{ withInserts, withPlugin, armed, plain };
    engine.updateTracks(tracks);
    if (fixture.hostedPluginPresent) engine.syncHostedPlugins(tracks);

    // Regions that really render, on two of the tracks.
    juce::File audio = writeSineWav("r25s2_region.wav");
    fixture.files.push_back(audio);

    AudioEngine::EngineAudioRegion first;
    first.regionId = "reg_1";
    first.trackId = "trk_inserts";
    first.filePath = audio.getFullPathName().toStdString();
    first.startBeat = 0.0;
    first.lengthBeats = 4.0;
    first.loopOriginalBpm = 100.0;

    AudioEngine::EngineAudioRegion second = first;
    second.regionId = "reg_2";
    second.trackId = "trk_plugin";
    second.startBeat = 2.0;

    engine.updateAudioRegions({ first, second });

    // Recording, armed and running, so the cycle rollover has writers to roll.
    std::map<std::string, AudioEngine::RecordingFileInfo> recording;
    juce::File take = tempDir().getChildFile("r25s2_take.wav");
    if (take.existsAsFile()) take.deleteFile();
    fixture.files.push_back(take);
    fixture.takeFile = take;
    recording["trk_armed"] = { take.getFullPathName().toStdString(), 0 };
    engine.startAudioRecording(recording, 0.0);

    // FOUND THE HARD WAY, and it is the reason this fixture reported zero
    // violations while two of the sitting's five rules were still open.
    // `startAudioRecording` opens the files and publishes the record snapshot;
    // it does NOT set the recording flag. `processAudioRecording` returns at its
    // first line unless `setRecording(true)` has been called, so every line of
    // the recording path -- the pass-writer creation of rule 4, the dropout log
    // of rule 3 -- was skipped, and the fixture reported clean about code it
    // never ran. Arming without recording is exactly the empty-project sin the
    // deleted F32 test was deleted for.
    engine.setRecording(true);

    engine.setPlaying(true);

    // One block outside the measurement, to let anything that legitimately
    // allocates on FIRST use do it before the count starts. A one-off setup
    // allocation is not the defect; an allocation every block is.
    juce::AudioBuffer<float> warmIn(1, kBlockSize);
    juce::AudioBuffer<float> warmOut(2, kBlockSize);
    juce::MidiBuffer warmMidi;
    warmIn.clear();
    warmOut.clear();
    engine.processBlock(warmIn, warmOut, warmMidi);

    return fixture;
}

void cleanUp(SongFixture& fixture) {
    // The pass files first: they are named after the take, so they have to go
    // before the take file is forgotten. Left behind, they accumulate one per
    // cycle per run in tests/temp.
    for (auto& pass : passFilesFor(fixture.takeFile)) {
        pass.deleteFile();
    }
    for (auto& file : fixture.files) {
        if (file.existsAsFile()) file.deleteFile();
    }
}

} // namespace

/*
 * The fixture's warranty. This case asserts nothing about the real-time rule; it
 * asserts that the fixture below is actually running the code the rule is about.
 *
 * It exists because the first version of this fixture armed recording without
 * turning it on, so `processAudioRecording` returned at its first line for all
 * thousand blocks and the proof reported a clean zero about a path it never
 * entered. A proof is only worth its fixture, and a fixture that quietly stops
 * reaching the dangerous code degrades into the empty-project test this file
 * replaced -- silently, and while still passing.
 *
 * So: the take must have grown past its header (audio was really written), and
 * at least one pass file must exist (the cycle really rolled over, which is the
 * only way rule 4's pass-writer path is reached). If either goes false, the
 * numbers in the cases below stop meaning anything, and this says so first.
 *
 * It is deliberately not guarded by TOCCO_RT_VERIFY_AVAILABLE: whether the
 * fixture records is a fact about the engine, not about the detector.
 */
TEST_CASE("R25 s2: the fixture really records and really rolls over",
          "[r25][r25_sitting2]") {
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    SongFixture fixture = buildSongLikeProject(engine);

    juce::AudioBuffer<float> input(1, kBlockSize);
    juce::AudioBuffer<float> output(2, kBlockSize);
    juce::MidiBuffer midi;

    // Not silence. A recording path fed zeros can be optimised or short-circuited
    // somewhere and still look like it ran; a signal cannot be mistaken for one.
    float* in = input.getWritePointer(0);
    for (int i = 0; i < kBlockSize; ++i) {
        in[i] = 0.25f * std::sin(2.0f * juce::MathConstants<float>::pi * 220.0f
                                 * (static_cast<float>(i) / static_cast<float>(kSampleRate)));
    }

    for (int block = 0; block < kBlocks; ++block) {
        output.clear();
        midi.clear();
        engine.processBlock(input, output, midi);
    }

    const auto passes = passFilesFor(fixture.takeFile);
    const juce::int64 takeBytes = fixture.takeFile.getSize();

    // A canonical WAV header is 44 bytes; JUCE writes a little more. Anything at
    // or under 128 bytes is a header and no audio.
    INFO("take file is " << takeBytes << " bytes");
    CHECK(takeBytes > 128);

    // kBlocks * kBlockSize samples is about 11.6 seconds; the cycle is 4 beats
    // at 100 BPM, which is 2.4 seconds. Four rollovers is the arithmetic; one is
    // all this needs to assert, because one proves the path is entered.
    INFO(passes.size() << " pass file(s) created by cycle rollover");
    CHECK(passes.size() >= 1);

    cleanUp(fixture);
}

#if TOCCO_RT_VERIFY_AVAILABLE

TEST_CASE("R25 s2: a project that resembles a song makes no real-time violation",
          "[r25][r25_sitting2][rt]") {
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    SongFixture fixture = buildSongLikeProject(engine);

    juce::AudioBuffer<float> input(1, kBlockSize);
    juce::AudioBuffer<float> output(2, kBlockSize);
    juce::MidiBuffer midi;
    input.clear();

    {
        // `processBlock` arms the tripwire itself, exactly as it does for a real
        // callback. An outer scope of our own would keep this test passing after
        // the engine stopped arming, which is the failure it must be able to show.
        ToccoTest::RtCapture capture;
        for (int block = 0; block < kBlocks; ++block) {
            output.clear();
            midi.clear();
            engine.processBlock(input, output, midi);
        }

        INFO("across " << kBlocks << " blocks: " << capture.describe());
        CHECK(capture.count() == 0);
    }

    cleanUp(fixture);
}

TEST_CASE("R25 s2: dragging a tempo node while the song plays makes no violation",
          "[r25][r25_sitting2][rt]") {
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    SongFixture fixture = buildSongLikeProject(engine);

    juce::AudioBuffer<float> input(1, kBlockSize);
    juce::AudioBuffer<float> output(2, kBlockSize);
    juce::MidiBuffer midi;
    input.clear();

    std::atomic<bool> keepDragging{true};
    std::atomic<int> dragTicks{0};

    {
        // Violations on EITHER thread count here: the point of this case is that
        // a message-thread `setTempoMap` must not make the audio thread wait.
        ToccoTest::RtCapture capture(/*allThreads=*/true);

        // This is `TempoLaneComponent::mouseDrag`, stated as a test: a tempo map
        // rebuilt and republished over and over while audio renders.
        auto dragger = std::async(std::launch::async, [&] {
            double bpm = 100.0;
            while (keepDragging.load(std::memory_order_acquire)) {
                TempoMap map = rampingTempoMap();
                map.events[1].bpm = bpm;
                bpm = (bpm >= 180.0) ? 100.0 : bpm + 1.0;
                engine.setTempoMap(map);
                dragTicks.fetch_add(1, std::memory_order_relaxed);
            }
        });

        for (int block = 0; block < kBlocks; ++block) {
            output.clear();
            midi.clear();
            engine.processBlock(input, output, midi);
        }

        keepDragging.store(false, std::memory_order_release);
        // Rule 23: bounded. A drag loop that will not stop must fail the test,
        // not hang the suite.
        REQUIRE(dragger.wait_for(std::chrono::seconds(5)) == std::future_status::ready);
        dragger.get();

        INFO("tempo republished " << dragTicks.load() << " times while rendering");
        INFO("across " << kBlocks << " blocks: " << capture.describe());
        CHECK(dragTicks.load() > 0);
        CHECK(capture.count() == 0);
    }

    cleanUp(fixture);
}

/*
 * ---------------------------------------------------------------------------
 * DIAGNOSTIC, hidden by default. Run with: unit_tests.exe [r25s2_diag]
 *
 * The proof above says how many violations there are. It cannot say WHERE,
 * because an allocation record names the scope that armed the tripwire and a
 * global `operator new` cannot see its own caller without a backtrace -- and a
 * backtrace on the audio thread is the very thing being policed
 * (R25 sitting 1 notes, section 2).
 *
 * Inside a test there is no real audio device and nothing to glitch, so the cost
 * is affordable HERE and only here. The handler below takes a backtrace, which
 * is safe from recursion because `rtReportViolation` disarms the thread for the
 * duration of the handler call.
 *
 * This is a tool for whoever has to repair the next violation, not a proof.
 * It asserts nothing about counts; it prints names.
 * ---------------------------------------------------------------------------
 */
namespace {

constexpr int kDiagCapacity = 4096;
std::string gDiagFrames[kDiagCapacity];
std::atomic<int> gDiagSeen{0};

/** Frames belonging to the machinery that REPORTS a violation rather than to the
    code that committed one. Without this every answer is "operator new", which
    looks like a diagnosis and points at the doctor. */
bool isReportingFrame(const juce::String& line) {
    static const char* const kReporting[] = {
        "getStackBacktrace", "AllocationReport", "rtReportViolation", "Tripwire",
        "operator new", "operator delete", "malloc", "free", "diagnosticHandler",
        "_Allocate", "std::"
    };
    for (const char* needle : kReporting) {
        if (line.containsIgnoreCase(needle)) return true;
    }
    return false;
}

void diagnosticHandler(const RtViolationRecord&) {
    const int slot = gDiagSeen.fetch_add(1, std::memory_order_relaxed);
    if (slot >= kDiagCapacity) return;

    juce::StringArray lines;
    lines.addLines(juce::SystemStats::getStackBacktrace());
    juce::StringArray kept;
    for (const auto& line : lines) {
        if (line.trim().isEmpty() || isReportingFrame(line)) continue;
        kept.add(line.trim().upToLastOccurrenceOf("+", false, false).trim());
        if (kept.size() >= 2) break;
    }
    gDiagFrames[slot] = kept.isEmpty() ? std::string("<no symbols>")
                                       : kept.joinIntoString(" <- ").toStdString();
}

} // namespace

TEST_CASE("R25 s2 DIAGNOSTIC: name the functions that violate", "[.][r25s2_diag]") {
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    SongFixture fixture = buildSongLikeProject(engine);

    juce::AudioBuffer<float> input(1, kBlockSize);
    juce::AudioBuffer<float> output(2, kBlockSize);
    juce::MidiBuffer midi;
    input.clear();

    gDiagSeen.store(0);
    auto previous = rtGetViolationHandler();
    rtSetViolationHandler(&diagnosticHandler);

    // Far fewer blocks than the proof: a backtrace per violation is slow, and a
    // fault that happens every block shows up in ten.
    for (int block = 0; block < 10; ++block) {
        output.clear();
        midi.clear();
        engine.processBlock(input, output, midi);
    }
    rtSetViolationHandler(previous);

    const int seen = std::min(gDiagSeen.load(), kDiagCapacity);
    std::vector<std::pair<std::string, int>> distinct;
    for (int i = 0; i < seen; ++i) {
        auto it = std::find_if(distinct.begin(), distinct.end(),
                               [i](const auto& d) { return d.first == gDiagFrames[i]; });
        if (it == distinct.end()) distinct.emplace_back(gDiagFrames[i], 1);
        else ++it->second;
    }
    std::sort(distinct.begin(), distinct.end(),
              [](const auto& a, const auto& b) { return a.second > b.second; });

    std::string report = std::to_string(gDiagSeen.load()) + " violation(s) in 10 blocks:";
    for (const auto& [frame, count] : distinct) {
        report += static_cast<char>(10);
        report += "  x" + std::to_string(count) + "  " + frame;
    }
    WARN(report);

    cleanUp(fixture);
}

#endif // TOCCO_RT_VERIFY_AVAILABLE
