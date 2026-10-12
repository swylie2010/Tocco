/*
 * test_r25s3_the_remainder_and_the_bound.cpp
 * =============================================================================
 * R25 sitting 3 — rules 1 to 4.
 *
 * WHERE THE EXPECTED VALUES COME FROM. The rule, not a baseline:
 *
 *     On the audio thread, do not allocate, do not take a lock, and do not
 *     touch the filesystem.
 *
 * so the expected violation count is ZERO; and, for the delay line:
 *
 *     a delay line asked for D samples of delay delays by exactly D samples,
 *
 * so the expected offset is D, for a D larger than the 65536 the old fixed
 * `size` field assumed.
 *
 * WHAT EACH CASE IS FOR
 *   1. A crashing plugin is reported, and reports nothing from the callback.
 *      Sitting 3 rule 1 moved the whole crash handler -- two log files, a
 *      quarantine append and a mutex -- onto the message thread. The crash must
 *      still reach Sowily, and it must reach him from the other side of a queue.
 *   2. A delay above 65536 samples comes out where it was asked for. Rule 4:
 *      `TrackPdcDelayLine::size` was a fixed 65536 that `prepare()` never
 *      updated, so a buffer grown past that was still indexed modulo 65536.
 *   3. A song with a sidechain compressor, a latency-bearing plugin and a
 *      reference track violates nothing -- INCLUDING ON ITS FIRST BLOCK, which
 *      is where rule 2's two remaining allocations lived. This case runs with no
 *      warm-up block on purpose: a first-use allocation is exactly the defect.
 *   4. A project file cannot declare unbounded automation lanes.
 *
 * WHAT THIS FILE DELIBERATELY DOES NOT CLAIM. The tripwire sees only locks taken
 * through `RtCheckedLock`, so it never saw the two raw `juce::ScopedLock`s the
 * reference track took on every block, and it cannot prove they are gone. That
 * is what the source check of rule 5 is for -- see
 * `test_r25s3_rt_callgraph_gate.cpp`. A test that cannot see a defect must not
 * be cited as evidence about it.
 * =============================================================================
 */

#include <catch2/catch_test_macros.hpp>

#include "RtViolationCapture.h"

#include <engine/AudioEngine.h>
#include <engine/MockPluginSupport.h>
#include <shadow/ShadowState.h>
#include <state/StateModels.h>

#include <juce_audio_basics/juce_audio_basics.h>

#include <cmath>
#include <string>
#include <vector>

#include "TestFixtures.h"

using namespace MusiqueBox;

namespace {

constexpr int kBlockSize = 512;
constexpr double kSampleRate = 44100.0;

/** A track carrying the plugin that throws on its second block. */
AudioEngine::EngineTrackInfo bombTrack() {
    AudioEngine::EngineTrackInfo track;
    track.id = "trk_bomb";
    track.type = TrackType::Audio;
    track.meterIndex = 0;

    InsertEffect bomb;
    bomb.id = "fx_bomb";
    bomb.type = EffectType::VstPlugin;
    bomb.pluginName = "Mock Bomb";
    bomb.pluginPath = "Mock Bomb_mock_identifier";
    bomb.isBypassed = false;
    track.inserts.push_back(bomb);
    return track;
}

/** A project JSON with `laneCount` automation lanes on one track. Nothing else
    about it has to be valid: the count pre-pass runs before anything is built. */
std::string projectWithAutomationLanes(int laneCount) {
    std::string lanes;
    for (int i = 0; i < laneCount; ++i) {
        if (i > 0) lanes += ",";
        lanes += "{\"parameter_id\":\"volume_" + std::to_string(i) + "\",\"points\":[]}";
    }
    // `project_metadata` and `tracks` are both required before the loader will read
    // anything else, so a fixture without them is refused for the wrong reason --
    // which is how the first version of this case passed while proving nothing.
    return std::string("{\"project_metadata\":{\"name\":\"cap fixture\",\"bpm\":120.0},")
         + "\"tracks\":[{\"id\":\"t1\",\"name\":\"T\",\"automation_lanes\":["
         + lanes + "]}]}";
}

} // namespace

/*
 * ---------------------------------------------------------------------------
 * Rule 4. The delay line's `size` tracks the buffer it actually allocated.
 * ---------------------------------------------------------------------------
 */
TEST_CASE("R25 s3: a delay longer than 65536 samples arrives where it was asked for",
          "[r25][r25_sitting3]") {
    TrackPdcDelayLine line;

    // Before this sitting `size` was declared 65536 and prepare() never touched
    // it, so this line allocated 108192 floats and then indexed 65536 of them.
    line.prepare(100000);
    REQUIRE(line.capacity() == line.bufferL.size());
    REQUIRE(line.capacity() == 108192);

    const int delay = 70000;               // above the old fixed size, deliberately
    const int totalSamples = delay + 2 * kBlockSize;

    juce::AudioBuffer<float> stream(2, totalSamples);
    stream.clear();
    stream.setSample(0, 0, 1.0f);          // one impulse, at the very first sample
    stream.setSample(1, 0, 1.0f);

    juce::AudioBuffer<float> block(2, kBlockSize);
    int impulseAt = -1;
    for (int start = 0; start + kBlockSize <= totalSamples; start += kBlockSize) {
        for (int ch = 0; ch < 2; ++ch) {
            block.copyFrom(ch, 0, stream, ch, start, kBlockSize);
        }
        line.process(block, kBlockSize, delay);
        for (int i = 0; i < kBlockSize; ++i) {
            if (block.getSample(0, i) > 0.5f && impulseAt < 0) {
                impulseAt = start + i;
            }
        }
    }

    INFO("impulse came back at sample " << impulseAt << ", asked for " << delay);
    CHECK(impulseAt == delay);
}

#if TOCCO_RT_VERIFY_AVAILABLE

/*
 * ---------------------------------------------------------------------------
 * Rule 1. The crash handler runs on the message thread, and still reports.
 * ---------------------------------------------------------------------------
 */
TEST_CASE("R25 s3: a plugin that crashes mid-song says nothing on the audio thread",
          "[r25][r25_sitting3][rt]") {
    REQUIRE(MockPlugins::enabled());

    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    const auto tracks = std::vector<AudioEngine::EngineTrackInfo>{ bombTrack() };
    MockPlugins::registerAll(engine.mKnownPluginList);

    // Mock Bomb quarantines ITSELF the first time it crashes, and the quarantine
    // file lives in %APPDATA% and outlives the run -- so on a machine that has ever
    // run this test or F36's, the plugin is refused at instantiation (SEC1) and the
    // crash under test never happens. Cleared before, and again after, so this test
    // neither depends on the last run nor sabotages the next one.
    engine.clearPluginQuarantine("Mock Bomb_mock_identifier");
    REQUIRE_FALSE(engine.isPluginQuarantined("Mock Bomb_mock_identifier"));

    engine.updateTracks(tracks);
    engine.syncHostedPlugins(tracks);
    engine.prepareToPlay(kSampleRate, kBlockSize);
    engine.setPlaying(true);

    // The fixture's warranty, and sitting 2's lesson: a crash test whose plugin
    // never loaded reports a clean audio thread about a path it never entered.
    REQUIRE(engine.isPluginMirrorLoaded("trk_bomb", "fx_bomb"));

    juce::AudioBuffer<float> input(1, kBlockSize);
    juce::AudioBuffer<float> output(2, kBlockSize);
    juce::MidiBuffer midi;
    input.clear();

    {
        ToccoTest::RtCapture capture;
        // Block one is ordinary; block two is where Mock Bomb throws. Both run
        // inside the capture, so the crash handling is measured, not just the
        // ordinary path.
        for (int block = 0; block < 4; ++block) {
            output.clear();
            midi.clear();
            REQUIRE_NOTHROW(engine.processBlock(input, output, midi));
        }
        INFO("during the crash: " << capture.describe());
        CHECK(capture.count() == 0);
    }

    // Nothing has been written yet -- that is the point of the queue. The record
    // is drained on the thread that is allowed to open files.
    engine.reclaimSnapshots();

    CHECK(engine.getPluginCrashReportCount() >= 1);
    const std::string status = engine.getEngineStatusMessage();
    INFO("engine status: " << status);
    CHECK(status.find("Mock Bomb") != std::string::npos);
    CHECK(status.find("crashed during playback") != std::string::npos);

    // The crash quarantined it. Leaving that behind would make the next run of this
    // file -- and of test_f36_sitting3_crash.cpp -- fail for a reason that has
    // nothing to do with either.
    CHECK(engine.isPluginQuarantined("Mock Bomb_mock_identifier"));
    engine.clearPluginQuarantine("Mock Bomb_mock_identifier");
}

/*
 * ---------------------------------------------------------------------------
 * Rule 2. The remainder: the sidechain buffer, the delay line and the reference
 * track, on the FIRST block as well as the thousandth.
 * ---------------------------------------------------------------------------
 */
TEST_CASE("R25 s3: the first block of a song with a sidechain and a reference track is clean",
          "[r25][r25_sitting3][rt]") {
    REQUIRE(MockPlugins::enabled());

    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;

    // Two tracks: one is the sidechain source, the other ducks against it and
    // carries a plugin with latency, so delay compensation is really applied.
    AudioEngine::EngineTrackInfo source;
    source.id = "trk_kick";
    source.type = TrackType::Audio;
    source.meterIndex = 0;

    AudioEngine::EngineTrackInfo ducked;
    ducked.id = "trk_bass";
    ducked.type = TrackType::Audio;
    ducked.meterIndex = 1;
    InsertEffect ducker;
    ducker.id = "fx_sidechain";
    ducker.type = EffectType::Compressor;
    ducker.parameters["threshold"] = -18.0f;
    ducker.sidechainTrackId = "trk_kick";
    ducked.inserts.push_back(ducker);

    AudioEngine::EngineTrackInfo latencyBearing;
    latencyBearing.id = "trk_late";
    latencyBearing.type = TrackType::Audio;
    latencyBearing.meterIndex = 2;
    MockPlugins::registerAll(engine.mKnownPluginList);
    MockPlugins::setMockPluginLatency("Mock MultiBus EQ", 4096);
    InsertEffect hosted;
    hosted.id = "fx_hosted";
    hosted.type = EffectType::VstPlugin;
    hosted.pluginName = "Mock MultiBus EQ";
    hosted.pluginPath = "Mock MultiBus EQ_mock_identifier";
    latencyBearing.inserts.push_back(hosted);

    const std::vector<AudioEngine::EngineTrackInfo> tracks{ source, ducked, latencyBearing };
    engine.updateTracks(tracks);
    engine.syncHostedPlugins(tracks);

    // prepareToPlay AFTER the plugins are installed, because that is where the
    // delay lines and the sidechain buffers are now sized -- from the graph
    // maximum as it stands (rule 2).
    engine.prepareToPlay(kSampleRate, kBlockSize);
    engine.setPlaying(true);

    juce::AudioBuffer<float> input(1, kBlockSize);
    juce::AudioBuffer<float> output(2, kBlockSize);
    juce::MidiBuffer midi;
    float* in = input.getWritePointer(0);
    for (int i = 0; i < kBlockSize; ++i) {
        in[i] = 0.3f * std::sin(2.0f * juce::MathConstants<float>::pi * 110.0f
                                * (static_cast<float>(i) / static_cast<float>(kSampleRate)));
    }

    {
        // NO WARM-UP BLOCK. Rule 2's two remaining allocations -- the delay line
        // grown when a delay first applied, the sidechain buffer sized on first
        // use -- both happen on the first block a track plays, which is exactly
        // what a warm-up block would hide.
        ToccoTest::RtCapture capture;
        for (int block = 0; block < 200; ++block) {
            output.clear();
            midi.clear();
            engine.processBlock(input, output, midi);
        }
        INFO("across 200 blocks from cold: " << capture.describe());
        CHECK(capture.count() == 0);
    }
}

#endif // TOCCO_RT_VERIFY_AVAILABLE

/*
 * ---------------------------------------------------------------------------
 * Rule 3. The per-block automation cost is bounded by the loader.
 *
 * The cap already existed -- `kMaxAutomationLanesPerTrack = 512`, enforced by
 * checkTrackCounts -- which the R25 spec did not know when it asked for one. So
 * this case is not a new bound; it is the bound asserted, because a limit no test
 * names is a limit the next refactor deletes without noticing.
 * ---------------------------------------------------------------------------
 */
TEST_CASE("R25 s3: a project cannot declare unbounded automation lanes on a track",
          "[r25][r25_sitting3]") {
    ProjectState project;
    std::string error;

    // The positive control: at the cap, whatever else the loader thinks of this
    // fixture, it must not be refused FOR THE CAP. A negative case with no positive
    // beside it cannot tell a working limit from a loader that refuses everything.
    const bool atCap = deserializeProject(projectWithAutomationLanes(ProjectLimits::kMaxAutomationLanesPerTrack),
                                          project, &error);
    INFO("at the cap: " << (atCap ? "loaded" : "refused: " + error));
    CHECK(error.find("automation_lanes") == std::string::npos);

    // One over is refused BY NAME, before a single lane is constructed.
    std::string refusal;
    ProjectState refused;
    CHECK_FALSE(deserializeProject(projectWithAutomationLanes(ProjectLimits::kMaxAutomationLanesPerTrack + 1),
                                   refused, &refusal));
    INFO("refusal: " << refusal);
    CHECK(refusal.find("automation_lanes") != std::string::npos);
    CHECK(refusal.find(std::to_string(ProjectLimits::kMaxAutomationLanesPerTrack)) != std::string::npos);
}
