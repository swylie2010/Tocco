/* ---------------------------------------------------------------------------
   Playback is the file (2026-09-28).

   WHAT THIS FILE PROVES. A region at default settings -- gain 1, track and
   master at 0 dB, centre pan, no inserts, song at the file's tempo and rate --
   plays the file's samples unchanged. Sowily heard the same song through Windows
   Media Player and through Tocco on the same speakers; Tocco's was "scratchy and
   distorted like it's on speakers that can't handle it". A render of that song
   through the real engine measured Tocco = 1.5000 x file on each channel
   (residual -239 dB), then a tanh soft clipper from 0.8 of full scale bending
   the boosted peaks. Two faults:
     1. a hard-coded 1.5x on every audio region (commit 7cd4cbb, 2026-08-18,
        "output gain boost", no reason recorded);
     2. the output safety clipper began at 0.8, so even at unity a mastered file
        that peaks near full scale was reshaped on every drum hit.

   HOW IT IS PROVED. The expectation is the file itself (Rule 25): the rendered
   samples must equal the decoded file's samples, not a number derived from the
   engine. Two tones: one at 0.5 of full scale (no stage may touch it) and one
   at 0.95 (above the old clipper knee, below full scale -- a normal mastered
   peak). A 16-bit file decodes exactly to float, so "equal" means within
   1e-6.

   COST (Rule 28). One 2-second stereo WAV (~380 KB) in a private temp folder;
   one offline render of 2 s. Measured addition to the suite: well under 1 s.
   --------------------------------------------------------------------------- */

#include <catch2/catch_test_macros.hpp>
#include <state/CommandVocabulary.h>
#include <state/StateModels.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_core/juce_core.h>
#include <cmath>
#include <memory>

using namespace MusiqueBox;

namespace {

constexpr int kRate = 48000;

/** One second at 0.5 of full scale, then one second at 0.95. Left and right
    differ in pitch so a channel swap or a mix of the two would show. */
juce::File writeTwoLevelFile(const juce::File& dir) {
    auto file = dir.getChildFile("two_levels.wav");
    juce::AudioBuffer<float> buf(2, 2 * kRate);
    for (int i = 0; i < 2 * kRate; ++i) {
        const float level = i < kRate ? 0.5f : 0.95f;
        const double t = static_cast<double>(i) / kRate;
        buf.setSample(0, i, level * static_cast<float>(std::sin(2.0 * juce::MathConstants<double>::pi * 220.0 * t)));
        buf.setSample(1, i, level * static_cast<float>(std::sin(2.0 * juce::MathConstants<double>::pi * 330.0 * t)));
    }
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::AudioFormatWriter> w(wav.createWriterFor(new juce::FileOutputStream(file), kRate, 2, 16, {}, 0));
    REQUIRE(w != nullptr);
    w->writeFromAudioSampleBuffer(buf, 0, buf.getNumSamples());
    return file;
}

juce::AudioBuffer<float> decode(const juce::File& file) {
    juce::AudioFormatManager fm;
    fm.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> r(fm.createReaderFor(file));
    REQUIRE(r != nullptr);
    juce::AudioBuffer<float> out(static_cast<int>(r->numChannels), static_cast<int>(r->lengthInSamples));
    r->read(&out, 0, out.getNumSamples(), 0, true, true);
    return out;
}

/** Everything at its default: the song Sowily played. */
juce::AudioBuffer<float> renderAtDefaults(const juce::File& file) {
    ProjectState project;
    project.bpm = 120.0;
    project.projectFilePath = file.getParentDirectory().getChildFile("fidelity.tocco").getFullPathName().toStdString();
    Track track;
    track.id = "trk_1";
    track.name = "Audio Track 1";
    track.type = TrackType::Audio;
    Region region;
    region.id = "rgn_1";
    region.type = RegionType::Audio;
    region.name = "two levels";
    region.startBeat = 0.0;
    region.lengthBeats = 4.0; // two seconds at 120 BPM
    region.loopOriginalBpm = 120.0;
    region.fileReference = file.getFullPathName().toStdString();
    track.regions.push_back(region);
    project.tracks.push_back(track);
    RenderRangeToBufferCommand cmd(0.0, 4.0, kRate, ""); // "" = the whole mix, through the master
    REQUIRE(cmd.execute(project));
    return cmd.getBuffer();
}

/** Largest difference between render and file over [from, to) samples, both channels. */
float worstDifference(const juce::AudioBuffer<float>& render, const juce::AudioBuffer<float>& file, int from, int to) {
    float worst = 0.0f;
    for (int c = 0; c < 2; ++c)
        for (int i = from; i < to; ++i)
            worst = std::max(worst, std::abs(render.getSample(c, i) - file.getSample(c, i)));
    return worst;
}

struct Fixture {
    juce::File dir;
    juce::AudioBuffer<float> file, render;
    Fixture() {
        dir = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("tocco_fidelity_" + juce::Uuid().toString());
        dir.createDirectory();
        auto wav = writeTwoLevelFile(dir);
        file = decode(wav);
        render = renderAtDefaults(wav);
        REQUIRE(render.getNumChannels() >= 2);
        REQUIRE(render.getNumSamples() >= 2 * kRate - 1);
    }
    ~Fixture() { dir.deleteRecursively(); }
};

} // namespace

TEST_CASE("Playback is the file: a region at default settings adds no gain", "[fidelity][playback]") {
    Fixture f;
    // Skip the first 10 ms: the engine may ramp in. The 0.5 tone touches no
    // clipper, so any difference here is gain the engine added.
    CHECK(worstDifference(f.render, f.file, 480, kRate - 480) < 1e-6f);
}

TEST_CASE("Playback is the file: a mastered peak below full scale is not reshaped", "[fidelity][playback]") {
    Fixture f;
    // 0.95 of full scale is an ordinary peak in a finished song. The output
    // safety stage may catch overs above 1.0; it must not bend this.
    CHECK(worstDifference(f.render, f.file, kRate + 480, 2 * kRate - 480) < 1e-6f);
}
