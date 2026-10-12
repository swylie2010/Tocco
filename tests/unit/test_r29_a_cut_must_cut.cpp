/* ---------------------------------------------------------------------------
   R29 -- A Cut Must Cut.

   WHAT THIS FILE PROVES. A region is a window onto a file. Shortening one --
   by a punch, by trim_region, by split_region -- must show LESS of the take at
   the take's own speed. Until this milestone it did the opposite: the engine
   measured the material with getNumSamples(), the whole decoded file, and fitted
   all of it into the shorter window, so Sowily's punch played everything before
   the repair at about double speed and everything after it fell silent.

   HOW IT IS PROVED. The source take is built so that its own shape says where
   in it you are: eight half-second beats, each one a quarter-second tone whose
   pitch rises beat by beat, then a quarter-second of silence. A trimmed head
   must therefore carry the FIRST FOUR of those pulses, at the pitches they had,
   on the beats they were on -- and a reading of the whole file crushed into the
   same time carries eight, which no tolerance can confuse with four.

   The expected values come from the promise, not from the engine's arithmetic
   (Rule 25): four beats at 120 BPM is two seconds, and two seconds of a 48 kHz
   file is 96,000 samples, whatever any function in src/ computes.

   COST (Rule 28). No AudioEngine or MainComponent on the stack -- every render
   goes through RenderRangeToBufferCommand, which heaps its own engine. Writes
   three WAV files of at most 4.8 s each to the system temp directory and deletes
   them; runs seven offline renders of at most 4 s of audio. Measured addition to
   the suite: under 5 s.
   --------------------------------------------------------------------------- */

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <engine/AudioStretcher.h>
#include <state/CommandVocabulary.h>
#include <state/StateModels.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_core/juce_core.h>
#include <cmath>
#include <memory>
#include <string>
#include <vector>

using namespace MusiqueBox;

namespace {

constexpr double kSR = 48000.0;
constexpr double kBpm = 120.0;
constexpr int kBeatSamples = 24000;      // 0.5 s at 120 BPM, 48 kHz
constexpr int kPulseSamples = 12000;     // the tone; the rest of the beat is silence
constexpr int kSourceBeats = 8;

/** A take whose shape says where in it you are.

    Beat k holds a quarter-second tone at 220*(k+1) Hz followed by a quarter
    second of silence. Two properties matter: the ONSETS are a clock (a pulse
    every half second), and each pulse's PITCH is a label (only beat 3 sounds at
    880 Hz). A reading that plays the wrong part of the file, or the right part
    at the wrong speed, breaks one or both. */
juce::AudioBuffer<float> makeMarkedTake(int beats, double sampleRate) {
    juce::AudioBuffer<float> buf(1, beats * kBeatSamples);
    buf.clear();
    for (int beat = 0; beat < beats; ++beat) {
        const double freq = 220.0 * static_cast<double>(beat + 1);
        for (int i = 0; i < kPulseSamples; ++i) {
            const double t = static_cast<double>(i) / sampleRate;
            buf.setSample(0, beat * kBeatSamples + i,
                          static_cast<float>(0.5 * std::sin(2.0 * juce::MathConstants<double>::pi * freq * t)));
        }
    }
    return buf;
}

/** Write a buffer to a real .wav, because the engine loads regions from disk. */
bool writeWav(const juce::File& file, const juce::AudioBuffer<float>& buf, double sampleRate) {
    file.deleteFile();
    juce::WavAudioFormat wavFormat;
    std::unique_ptr<juce::FileOutputStream> out(file.createOutputStream());
    if (out == nullptr) return false;
    std::unique_ptr<juce::AudioFormatWriter> writer(
        wavFormat.createWriterFor(out.release(), sampleRate, 1, 24, {}, 0));
    if (writer == nullptr) return false;
    return writer->writeFromAudioSampleBuffer(buf, 0, buf.getNumSamples());
}

/** Where each pulse STARTS, in seconds, read out of a rendered buffer.

    A pulse has started when the signal crosses a tenth of full scale after at
    least a tenth of a second of quiet, which is far enough from both the noise
    floor and the gap between pulses that no threshold argument is needed. */
std::vector<double> pulseOnsets(const juce::AudioBuffer<float>& buf, double sampleRate) {
    std::vector<double> onsets;
    int quiet = static_cast<int>(0.1 * sampleRate);
    for (int i = 0; i < buf.getNumSamples(); ++i) {
        if (std::abs(buf.getSample(0, i)) > 0.05f) {
            if (quiet >= static_cast<int>(0.1 * sampleRate)) {
                onsets.push_back(static_cast<double>(i) / sampleRate);
            }
            quiet = 0;
        } else {
            ++quiet;
        }
    }
    return onsets;
}

/** Root mean square of one channel over a half-open sample range. */
float rmsOver(const juce::AudioBuffer<float>& buf, int from, int to) {
    from = std::max(0, from);
    to = std::min(to, buf.getNumSamples());
    if (to <= from) return 0.0f;
    double sum = 0.0;
    for (int i = from; i < to; ++i) {
        const double v = buf.getSample(0, i);
        sum += v * v;
    }
    return static_cast<float>(std::sqrt(sum / static_cast<double>(to - from)));
}

/** The largest gap between a render and the take it should be showing, once the
    two are put on the same scale.

    The render is not the file: the region path multiplies by a fixed 1.5 and the
    mixer has its own opinion, and none of that is what this file is about. So
    both signals are divided by their own peak first, and what is compared is the
    WAVEFORM. `sourceFrom` is where in the take the region is supposed to start. */
float worstNormalisedDifference(const juce::AudioBuffer<float>& render,
                                const juce::AudioBuffer<float>& source,
                                int sourceFrom, int compareSamples) {
    const float renderPeak = render.getMagnitude(0, 0, render.getNumSamples());
    const float sourcePeak = source.getMagnitude(0, sourceFrom, compareSamples);
    if (renderPeak <= 1.0e-6f || sourcePeak <= 1.0e-6f) return 1.0f;
    float worst = 0.0f;
    for (int i = 0; i < compareSamples; ++i) {
        const float a = render.getSample(0, i) / renderPeak;
        const float b = source.getSample(0, sourceFrom + i) / sourcePeak;
        worst = std::max(worst, std::abs(a - b));
    }
    return worst;
}

/** A project holding one audio track with one region over the whole take.

    `loopOriginalBpm` is set the way a RECORDING sets it -- to the project's own
    tempo -- because that stamp is what puts recorded audio inside the tempo-fit
    path at all, and therefore what made a cut misbehave. */
ProjectState projectOverTake(const juce::File& wav, double bpm, double takeBeats) {
    ProjectState project;
    project.bpm = bpm;
    // A project owns its audio (R22 s1): the engine resolves a region's file
    // against the project's own folder, so a project with no file path at all
    // finds nothing and renders silence. The take sits beside the project file.
    project.projectFilePath = wav.getParentDirectory()
                                  .getChildFile("r29_cut.tocco").getFullPathName().toStdString();

    Track track;
    track.id = "trk_1";
    track.name = "Vocal";
    track.type = TrackType::Audio;

    Region region;
    region.id = "rgn_1";
    region.type = RegionType::Audio;
    region.name = "Take 1";
    region.startBeat = 0.0;
    region.lengthBeats = takeBeats;
    region.clipStartBeat = 0.0;
    region.loopOriginalBpm = bpm;
    region.fileReference = wav.getFullPathName().toStdString();

    track.regions.push_back(region);
    project.tracks.push_back(track);
    return project;
}

/** Render a beat range of a project through the real offline engine. */
juce::AudioBuffer<float> renderBeats(ProjectState& project, double fromBeat, double toBeat) {
    RenderRangeToBufferCommand cmd(fromBeat, toBeat, static_cast<int>(kSR), "trk_1");
    REQUIRE(cmd.execute(project));
    return cmd.getBuffer();
}

/** Somewhere to put a take that no other test is using.

    Each case gets its own directory, because the project file lives beside the
    take and two cases sharing a folder would share a project path. */
juce::File takeFile(const juce::String& caseDir, const juce::String& name) {
    juce::File dir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                         .getChildFile("ToccoTest_R29").getChildFile(caseDir);
    dir.createDirectory();
    return dir.getChildFile(name);
}

} // namespace

TEST_CASE("R29: a region shortened by trim_region shows half its take, not all of it twice as fast", "[r29]") {
    const juce::File wav = takeFile("trim", "take.wav");
    const juce::AudioBuffer<float> take = makeMarkedTake(kSourceBeats, kSR);
    REQUIRE(writeWav(wav, take, kSR));

    ProjectState project = projectOverTake(wav, kBpm, static_cast<double>(kSourceBeats));

    TrimRegionCommand trim("rgn_1", 0.0, 4.0);
    REQUIRE(trim.execute(project));
    REQUIRE_THAT(project.tracks[0].regions[0].lengthBeats, Catch::Matchers::WithinAbs(4.0, 1e-9));

    const juce::AudioBuffer<float> render = renderBeats(project, 0.0, 4.0);

    // Four beats at 120 BPM is two seconds, and two seconds at 48 kHz is 96,000
    // samples. Neither figure comes from the engine.
    REQUIRE(render.getNumSamples() >= 96000);

    // The head is audible for its whole length -- the second half of a trimmed
    // region is exactly where the old behaviour went silent.
    REQUIRE(rmsOver(render, 0, 48000) > 0.05f);
    REQUIRE(rmsOver(render, 48000, 96000) > 0.05f);

    // Four pulses, on the four beats, and no fifth one inside the region.
    const auto onsets = pulseOnsets(render, kSR);
    REQUIRE(onsets.size() == 4);
    for (int beat = 0; beat < 4; ++beat) {
        REQUIRE_THAT(onsets[static_cast<size_t>(beat)],
                     Catch::Matchers::WithinAbs(0.5 * beat, 0.01));
    }

    // And it is the take's own waveform, sample for sample.
    REQUIRE(worstNormalisedDifference(render, take, 0, 96000) < 0.05f);

    wav.deleteFile();
}

TEST_CASE("R29: a region shortened by split_region shows half its take, not all of it twice as fast", "[r29]") {
    const juce::File wav = takeFile("split", "take.wav");
    const juce::AudioBuffer<float> take = makeMarkedTake(kSourceBeats, kSR);
    REQUIRE(writeWav(wav, take, kSR));

    ProjectState project = projectOverTake(wav, kBpm, static_cast<double>(kSourceBeats));

    SplitRegionCommand split("rgn_1", 4.0);
    REQUIRE(split.execute(project));
    REQUIRE(project.tracks[0].regions.size() == 2);

    const juce::AudioBuffer<float> firstHalf = renderBeats(project, 0.0, 4.0);
    REQUIRE(firstHalf.getNumSamples() >= 96000);
    REQUIRE(worstNormalisedDifference(firstHalf, take, 0, 96000) < 0.05f);

    // The SECOND piece of a split is the half of the take nobody had heard since
    // the regression: it starts four beats in, and it must sound.
    const juce::AudioBuffer<float> secondHalf = renderBeats(project, 4.0, 8.0);
    REQUIRE(secondHalf.getNumSamples() >= 96000);
    REQUIRE(rmsOver(secondHalf, 0, 96000) > 0.05f);
    REQUIRE(worstNormalisedDifference(secondHalf, take, 96000, 96000) < 0.05f);

    wav.deleteFile();
}

TEST_CASE("R29: a punched take keeps its head at speed and its tail audible", "[r29]") {
    const juce::File wav = takeFile("punch", "take.wav");
    const juce::AudioBuffer<float> take = makeMarkedTake(kSourceBeats, kSR);
    REQUIRE(writeWav(wav, take, kSR));

    ProjectState project = projectOverTake(wav, kBpm, static_cast<double>(kSourceBeats));
    project.punchEnabled = true;
    project.punchInBeat = 4.0;
    project.punchOutBeat = 6.0;

    // The punch region is the new pass. It is deliberately NOT given the take's
    // file: what is on trial is what happens to the two pieces of the OLD take
    // either side of it.
    Region punch;
    punch.id = "rgn_punch";
    punch.type = RegionType::Audio;
    punch.startBeat = 4.0;
    punch.lengthBeats = 2.0;
    punch.loopOriginalBpm = kBpm;
    project.tracks[0].regions.push_back(punch);

    // This is the same call CommitRecordingCommand::recordPunchReshape makes.
    applyPunchSeams(project, project.tracks[0], "rgn_punch");

    const Region* head = nullptr;
    const Region* tail = nullptr;
    for (const auto& r : project.tracks[0].regions) {
        if (r.name.find("(pre-punch)") != std::string::npos) head = &r;
        if (r.name.find("(post-punch)") != std::string::npos) tail = &r;
    }
    REQUIRE(head != nullptr);
    REQUIRE(tail != nullptr);
    REQUIRE(tail->clipStartBeat > 0.0);

    // THE TAIL IS ASSERTED FIRST, ON PURPOSE. A failing REQUIRE ends the case,
    // so whichever clause comes first is the one a future reader sees go red --
    // and the clause Sowily reported is "everything after the punch fell silent."
    // Beats 6..8 of the timeline are beats 6..8 of the take, and they must be as
    // loud there as they are in the file.
    const juce::AudioBuffer<float> tailRender = renderBeats(project, 6.0, 8.0);
    REQUIRE(tailRender.getNumSamples() >= 48000);
    const float tailRms = rmsOver(tailRender, 0, 48000);
    const float sourceRms = rmsOver(take, 6 * kBeatSamples, 8 * kBeatSamples);
    REQUIRE(sourceRms > 0.05f);
    REQUIRE(tailRms > 0.5f * sourceRms);

    const auto tailOnsets = pulseOnsets(tailRender, kSR);
    REQUIRE(tailOnsets.size() == 2);

    // THE HEAD. Everything before the repair, at the speed it was played: four
    // pulses on four beats, not eight crammed into the same two seconds.
    const juce::AudioBuffer<float> headRender = renderBeats(project, 0.0, 4.0);
    const auto headOnsets = pulseOnsets(headRender, kSR);
    REQUIRE(headOnsets.size() == 4);
    REQUIRE_THAT(headOnsets[3], Catch::Matchers::WithinAbs(1.5, 0.01));
    REQUIRE(worstNormalisedDifference(headRender, take, 0, 90000) < 0.05f);

    wav.deleteFile();
}

TEST_CASE("R29: the assertions can fail -- the whole-file reading does not pass them", "[r29]") {
    // Rule 27's question, asked of an assertion rather than a gate: would this
    // test have gone red on 2026-08-29? The two readings are built side by side
    // here -- the region's clip window, and the whole file fitted into the same
    // length, which is what `bb45105` shipped -- and the second one is required
    // to FAIL the comparison the first one passes.
    const juce::AudioBuffer<float> take = makeMarkedTake(kSourceBeats, kSR);

    const RegionSourceWindow window = regionSourceWindow(0.0, 4.0, kBpm, kSR, take.getNumSamples());
    REQUIRE(window.startSample == 0);
    REQUIRE(window.numSamples == 96000);

    // The correct reading: half the take, at its own speed, needs no stretch.
    juce::AudioBuffer<float> trimmed(1, 96000);
    for (int i = 0; i < 96000; ++i) trimmed.setSample(0, i, take.getSample(0, i));
    REQUIRE(worstNormalisedDifference(trimmed, take, 0, 96000) < 0.05f);
    REQUIRE(pulseOnsets(trimmed, kSR).size() == 4);

    // The regression's reading: all 192,000 samples fitted into 96,000.
    std::vector<std::pair<int, int>> wholeFile = {{take.getNumSamples(), 96000}};
    auto compressed = AudioStretcher::stretchAndTransposeBufferForRegionSegmented(take, kSR, wholeFile, 0.0);
    REQUIRE(compressed != nullptr);
    REQUIRE(compressed->getNumSamples() == 96000);
    REQUIRE(worstNormalisedDifference(*compressed, take, 0, 96000) > 0.05f);

    // NOT "== 8". Measured, not assumed: crushing 4 s into 2 s smears the tone
    // across the gaps it used to leave, and the onset reader finds ONE run of
    // sound where the correct reading finds four. That still discriminates --
    // the compressed reading cannot present four pulses on four beats -- and it
    // is what the instrument actually reports, which is the only thing that may
    // be written down.
    REQUIRE(pulseOnsets(*compressed, kSR).size() != 4);
}

TEST_CASE("R29: a genuine loop still stretches to the song's tempo", "[r29]") {
    // The repair must not buy a correct cut with a broken loop. This take was
    // played at 100 BPM; the song runs at 120; the region shows all of it. Its
    // eight pulses must land on the song's eight beats, which they can only do
    // if the file is still being fitted to the tempo.
    const double loopBpm = 100.0;
    const int loopBeatSamples = static_cast<int>(60.0 / loopBpm * kSR);
    juce::AudioBuffer<float> loopTake(1, kSourceBeats * loopBeatSamples);
    loopTake.clear();
    for (int beat = 0; beat < kSourceBeats; ++beat) {
        for (int i = 0; i < kPulseSamples; ++i) {
            const double t = static_cast<double>(i) / kSR;
            loopTake.setSample(0, beat * loopBeatSamples + i,
                               static_cast<float>(0.5 * std::sin(2.0 * juce::MathConstants<double>::pi * 440.0 * t)));
        }
    }

    const juce::File wav = takeFile("loop", "take.wav");
    REQUIRE(writeWav(wav, loopTake, kSR));

    ProjectState project = projectOverTake(wav, kBpm, static_cast<double>(kSourceBeats));
    project.tracks[0].regions[0].loopOriginalBpm = loopBpm;

    const juce::AudioBuffer<float> render = renderBeats(project, 0.0, 8.0);
    REQUIRE(render.getNumSamples() >= 8 * kBeatSamples);

    const auto onsets = pulseOnsets(render, kSR);
    REQUIRE(onsets.size() == 8);

    // WHAT IS ASSERTED IS THE SPACING, NOT THE ABSOLUTE POSITION, and the
    // difference is a measurement rather than a convenience. The stretcher puts
    // the first pulse at 0.1016 s instead of 0: a phase vocoder's group delay is
    // half its window, and nothing in Tocco compensates for it. That is a real
    // defect, it is named in this milestone's notes, and it is NOT this test's
    // subject -- a milestone about trimming must not quietly acquire a second
    // one. What "a loop follows the song" means is that its eight pulses arrive
    // half a second apart at 120 BPM instead of the 0.6 s they were played at,
    // and that is what is checked, on every gap.
    INFO("first onset " << onsets.front() << " s (uncompensated stretcher latency)");
    for (size_t i = 1; i < onsets.size(); ++i) {
        REQUIRE_THAT(onsets[i] - onsets[i - 1], Catch::Matchers::WithinAbs(0.5, 0.02));
    }
    // And it is emphatically not the 0.6 s spacing of the unstretched file.
    REQUIRE(onsets.back() - onsets.front() < 3.6);

    wav.deleteFile();
}

TEST_CASE("R29: a clip window is clamped to the material that exists", "[r29]") {
    // A region can outlive its file -- a take dragged longer than it was played.
    // The window is then everything that is left, and a region that starts past
    // the end of its own file shows nothing rather than reading off the end.
    const int total = 96000;

    const RegionSourceWindow inside = regionSourceWindow(2.0, 2.0, kBpm, kSR, total);
    REQUIRE(inside.startSample == 48000);
    REQUIRE(inside.numSamples == 48000);

    const RegionSourceWindow overrun = regionSourceWindow(2.0, 40.0, kBpm, kSR, total);
    REQUIRE(overrun.startSample == 48000);
    REQUIRE(overrun.numSamples == 48000);

    const RegionSourceWindow pastEnd = regionSourceWindow(20.0, 4.0, kBpm, kSR, total);
    REQUIRE(pastEnd.startSample == total);
    REQUIRE(pastEnd.numSamples == 0);

    // A file with no tempo stamp cannot turn a beat into a sample, so the whole
    // file is the window and nothing is trimmed on a guess.
    const RegionSourceWindow noTempo = regionSourceWindow(2.0, 4.0, 0.0, kSR, total);
    REQUIRE(noTempo.startSample == 0);
    REQUIRE(noTempo.numSamples == total);
}
