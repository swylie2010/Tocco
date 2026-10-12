/*
 * test_f34c_sitting1_punch_replaces_the_span.cpp
 * =============================================================================
 * F34c sitting 1's Rule 25 proof: the numbers below come from what Sowily was
 * promised, not from the code that has to deliver it.
 *
 * The promise is "punch in over one bad line and keep everything either side of
 * it". So the test records a punch over a take of a known tone, then RENDERS
 * the track and listens to the result:
 *
 *   - beats 0 to 4     the original material, untouched
 *   - beats 4 to 8     the new material, and only the new material
 *   - beats 8 to 16    the original material again
 *
 * The two boundaries are hand-computed and hard-coded: 4 beats at 120 BPM is
 * 2.0 seconds, which at 44,100 Hz is sample 88,200; 8 beats is sample 176,400.
 * Neither number is read back from the writer, the region, or the engine -- if
 * the production arithmetic were inverted these would go red, which is the
 * whole point of Rule 25.
 *
 * The second case measures the seams. An equal-power crossfade is the one whose
 * two gains satisfy g1^2 + g2^2 = 1, so the loudness across the join does not
 * dip. It is measured as summed power in short windows walked across the seam,
 * with the two materials at the SAME amplitude (otherwise a level change would
 * be indistinguishable from a bad fade) and at frequencies far enough apart
 * that their cross-term averages away inside one window.
 * =============================================================================
 */

#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>
#include <state/StateModels.h>
#include <state/CommandVocabulary.h>
#include <engine/AudioEngine.h>
#include <juce_audio_formats/juce_audio_formats.h>

#include "TestFixtures.h"

#include <cmath>
#include <vector>

using namespace MusiqueBox;
using Catch::Approx;

namespace {

constexpr double kSampleRate = 44100.0;
constexpr int    kBlockSize = 512;
constexpr double kBpm = 120.0;

/** 4 beats at 120 BPM = 2.0 s. Written out rather than derived so the test
    carries the arithmetic a musician would do. */
constexpr int kPunchInSample = 88200;
constexpr int kPunchOutSample = 176400;
/** The seam fade is 0.05 beats = 25 ms = 1,102.5 samples. A window of 2,205
    samples clears it on either side with room to spare. */
constexpr int kSeamClearance = 2205;

void writeToneFile(const juce::File& file, double freq, float amp, int numSamples) {
    auto stream = std::make_unique<juce::FileOutputStream>(file);
    juce::WavAudioFormat fmt;
    auto* writer = fmt.createWriterFor(stream.release(), kSampleRate, 1, 16, {}, 0);
    REQUIRE(writer != nullptr);
    juce::AudioBuffer<float> buf(1, numSamples);
    for (int s = 0; s < numSamples; ++s) {
        buf.setSample(0, s, amp * static_cast<float>(std::sin(2.0 * juce::MathConstants<double>::pi * freq * s / kSampleRate)));
    }
    writer->writeFromAudioSampleBuffer(buf, 0, numSamples);
    delete writer;
}

float peakBetween(const std::vector<float>& pcm, int from, int to) {
    float peak = 0.0f;
    int last = std::min(to, static_cast<int>(pcm.size()));
    for (int s = std::max(0, from); s < last; ++s) peak = std::max(peak, std::abs(pcm[s]));
    return peak;
}

/** Zero crossings per second -- twice the fundamental for a clean sine. */
double crossingsPerSecond(const std::vector<float>& pcm, int from, int to) {
    int last = std::min(to, static_cast<int>(pcm.size()));
    int first = std::max(1, from);
    int crossings = 0;
    for (int s = first; s < last; ++s) {
        if ((pcm[s - 1] <= 0.0f && pcm[s] > 0.0f) || (pcm[s - 1] >= 0.0f && pcm[s] < 0.0f)) ++crossings;
    }
    return crossings * kSampleRate / static_cast<double>(last - first);
}

double meanSquare(const std::vector<float>& pcm, int from, int count) {
    double sum = 0.0;
    for (int s = from; s < from + count; ++s) sum += static_cast<double>(pcm[s]) * pcm[s];
    return sum / count;
}

/** Set up a one-track project holding origFile from beat 0, armed to record. */
void buildProject(ProjectState& project, const juce::File& tempDir, const juce::File& origFile, double origLengthBeats) {
    project.bpm = kBpm;
    project.projectFilePath = tempDir.getChildFile("punch_proof.tocco").getFullPathName().toStdString();
    tempDir.getChildFile("recorded_audio").createDirectory();

    Track track;
    track.id = "trk_vox";
    track.name = "Vocal";
    track.type = TrackType::Audio;
    track.isArmed = true;

    Region region;
    region.id = "rgn_orig";
    region.type = RegionType::Audio;
    region.name = "The take with one bad line";
    region.startBeat = 0.0;
    region.lengthBeats = origLengthBeats;
    region.fileReference = origFile.getFullPathName().toStdString();
    track.regions.push_back(region);
    project.tracks.push_back(track);
}

/** Record a punch of punchFreq/punchAmp over beats 4-8 and commit it. */
void punchOver(ProjectState& project, AudioEngine& engine, UndoStack& stack, double punchFreq, float punchAmp) {
    REQUIRE(stack.executeCommand(std::make_unique<SetPunchBoundsCommand>(engine, 4.0, 8.0), project));
    REQUIRE(stack.executeCommand(std::make_unique<TogglePunchCommand>(engine, true), project));

    engine.setPlayheadBeats(3.0);
    REQUIRE(stack.executeCommand(std::make_unique<ToggleRecordingCommand>(engine), project));

    juce::AudioBuffer<float> input(1, kBlockSize);
    juce::AudioBuffer<float> output(2, kBlockSize);
    juce::MidiBuffer midi;

    // Beats 3 to 9: a beat of pre-roll, the punch, a beat of post-roll.
    int blocks = static_cast<int>(3.0 * kSampleRate / kBlockSize);
    for (int b = 0; b < blocks; ++b) {
        // The phase runs on across block boundaries. Refilling every block from
        // sample 0 restarts the sine 86 times a second, and each restart is a
        // step the zero-crossing count reads as extra pitch -- a fault in the
        // fixture that would be reported as a fault in the punch.
        for (int s = 0; s < kBlockSize; ++s) {
            long long n = static_cast<long long>(b) * kBlockSize + s;
            input.setSample(0, s, punchAmp * static_cast<float>(std::sin(2.0 * juce::MathConstants<double>::pi * punchFreq * static_cast<double>(n) / kSampleRate)));
        }
        engine.processBlock(input, output, midi);
        // The recorder hands its samples to a background writer through a
        // 32,768-sample FIFO and reports a dropout rather than blocking when it
        // is full. A test that calls processBlock in a tight loop fills that FIFO
        // in 64 blocks and then records nothing -- which is the harness running
        // faster than real time, not a fault in the recorder. Yielding lets the
        // writer thread drain, as the passing of actual time would.
        if (b % 4 == 3) juce::Thread::sleep(1);
    }

    std::vector<AudioEngine::RecordedAudioFile> recorded;
    engine.stopAudioRecording(recorded);
    REQUIRE(!recorded.empty());
    REQUIRE(stack.executeCommand(
        std::make_unique<CommitRecordingCommand>(std::vector<RecordedMidiNote>{}, recorded, &engine), project));
}

/** Play the project from beat 0 and keep the left channel. */
std::vector<float> renderFromTheTop(AudioEngine& engine, int numSamples) {
    engine.setRecording(false);
    engine.setPlayheadBeats(0.0);
    engine.setPlaying(true);

    juce::AudioBuffer<float> silence(1, kBlockSize);
    silence.clear();
    juce::AudioBuffer<float> output(2, kBlockSize);
    juce::MidiBuffer midi;

    std::vector<float> pcm;
    pcm.reserve(static_cast<size_t>(numSamples) + kBlockSize);
    while (static_cast<int>(pcm.size()) < numSamples) {
        output.clear();
        engine.processBlock(silence, output, midi);
        const float* left = output.getReadPointer(0);
        for (int s = 0; s < kBlockSize; ++s) pcm.push_back(left[s]);
    }
    engine.setPlaying(false);
    return pcm;
}

} // namespace

TEST_CASE("F34c s1: a punch replaces its window and keeps the take either side", "[f34c][punch][sitting1]") {
    juce::File tempDir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                             .getChildFile("ToccoTest_F34c_S1_Material");
    if (tempDir.exists()) tempDir.deleteRecursively();
    tempDir.createDirectory();

    // 16 beats at 120 BPM = 8.0 s = 352,800 samples of a 440 Hz tone at 0.5.
    juce::File origFile = tempDir.getChildFile("recorded_audio").getChildFile("orig_take.wav");
    origFile.getParentDirectory().createDirectory();
    writeToneFile(origFile, 440.0, 0.5f, 352800);

    ProjectState project;
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    UndoStack stack;

    buildProject(project, tempDir, origFile, 16.0);
    engine.prepareToPlay(kSampleRate, kBlockSize);
    engine.syncProjectGlobalState(project);
    REQUIRE(syncEngineTracks(project, engine));

    // The new material is an octave up and half the level -- both differences
    // are audible in the render and neither can be produced by the old file.
    punchOver(project, engine, stack, 880.0, 0.25f);

    std::vector<float> pcm = renderFromTheTop(engine, 352800);

    // What is heard before the punch, inside it, and after it.
    float before = peakBetween(pcm, 22050, kPunchInSample - kSeamClearance);
    float inside = peakBetween(pcm, kPunchInSample + kSeamClearance, kPunchOutSample - kSeamClearance);
    float after = peakBetween(pcm, kPunchOutSample + kSeamClearance, 330000);

    CAPTURE(before, inside, after);
    REQUIRE(before > 0.01f);

    // The original was recorded at 0.5 and the punch at 0.25, so the punch is
    // half the level. The monitor path applies its own fixed makeup gain to
    // every region alike, so the RATIO is the promise that survives it.
    REQUIRE(inside / before == Approx(0.5).margin(0.05));
    REQUIRE(after / before == Approx(1.0).margin(0.05));

    // 440 Hz crosses zero 880 times a second; 880 Hz crosses 1760 times.
    REQUIRE(crossingsPerSecond(pcm, 22050, kPunchInSample - kSeamClearance) == Approx(880.0).margin(20.0));
    REQUIRE(crossingsPerSecond(pcm, kPunchInSample + kSeamClearance, kPunchOutSample - kSeamClearance) == Approx(1760.0).margin(30.0));
    REQUIRE(crossingsPerSecond(pcm, kPunchOutSample + kSeamClearance, 330000) == Approx(880.0).margin(20.0));

    // And the change happens AT the beat Sowily set, not near it: the last
    // stretch of audio before sample 88,200 is still entirely the old take,
    // and the first stretch after sample 176,400 is the old take again.
    REQUIRE(peakBetween(pcm, kPunchInSample - kSeamClearance, kPunchInSample - 100) / before == Approx(1.0).margin(0.05));
    REQUIRE(crossingsPerSecond(pcm, kPunchInSample - kSeamClearance, kPunchInSample - 100) == Approx(880.0).margin(40.0));
    REQUIRE(peakBetween(pcm, kPunchOutSample + 100, kPunchOutSample + kSeamClearance) / before == Approx(1.0).margin(0.05));

    tempDir.deleteRecursively();
}

TEST_CASE("F34c s1: neither punch seam dips in loudness", "[f34c][punch][sitting1]") {
    juce::File tempDir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                             .getChildFile("ToccoTest_F34c_S1_Seams");
    if (tempDir.exists()) tempDir.deleteRecursively();
    tempDir.createDirectory();

    juce::File origFile = tempDir.getChildFile("recorded_audio").getChildFile("orig_take.wav");
    origFile.getParentDirectory().createDirectory();
    writeToneFile(origFile, 440.0, 0.5f, 352800);

    ProjectState project;
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    UndoStack stack;

    buildProject(project, tempDir, origFile, 16.0);
    engine.prepareToPlay(kSampleRate, kBlockSize);
    engine.syncProjectGlobalState(project);
    REQUIRE(syncEngineTracks(project, engine));

    // Same amplitude on both sides, so any change in power across the seam is
    // the fade's doing. 4,400 Hz against 440 Hz puts many whole cycles of their
    // difference inside each measuring window, so the two tones' cross-term
    // averages to nothing and the measurement is of power, not of phase.
    punchOver(project, engine, stack, 4400.0, 0.5f);

    std::vector<float> pcm = renderFromTheTop(engine, 352800);

    const int window = 441; // 10 ms
    for (int seam : { kPunchInSample, kPunchOutSample }) {
        double loudest = 0.0;
        double quietest = 1e9;
        // Walk from a window before the seam to a window after the fade ends.
        for (int start = seam - window; start + window <= seam + 2 * window; start += window / 2) {
            double power = meanSquare(pcm, start, window);
            loudest = std::max(loudest, power);
            quietest = std::min(quietest, power);
        }
        REQUIRE(quietest > 0.0);
        double dipDb = 10.0 * std::log10(loudest / quietest);
        INFO("seam at sample " << seam << " dips " << dipDb << " dB");
        REQUIRE(dipDb < 0.5);
    }

    tempDir.deleteRecursively();
}
