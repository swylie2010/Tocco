/**
 * R23 sitting 1 — Every Number Is A Measurement: loudness that is loudness.
 *
 * Where the expected values come from (Rule 25). Not one of the figures below
 * is taken from what Tocco's own code returns:
 *
 *  - -20.0 LUFS for a stereo 1 kHz sine at -20 dBFS is fixed by ITU-R BS.1770-4
 *    itself. 1 kHz sits where the K-weighting chain has about +0.69 dB of gain,
 *    and the standard's -0.691 dB offset is defined to cancel exactly that, so
 *    the reading lands on the signal's own level. Note "stereo": the sum runs
 *    over channels, so the SAME sine in mono reads -23.0 LUFS. That asymmetry
 *    is asserted below too, because it is the thing a channel-summing mistake
 *    would break.
 *  - The K-weighting coefficients are checked against the standard's published
 *    48 kHz table, digit for digit.
 *  - The true-peak figures were computed independently in Python from the
 *    Annex 2 coefficient table before any of this C++ existed:
 *      full-scale Fs/4 square -> sample peak  0.0000 dBFS, true peak +3.0550 dBTP
 *      same square at -20 dBFS -> sample peak -20.0000 dBFS, true peak -16.9450 dBTP
 *
 * ON THE SPEC'S SQUARE-WAVE PROOF. R23 §1 asks for one fixture that reports "a
 * true peak above 0 dBFS" while "its sample peak reads -20 dBFS". No signal can
 * do both: inter-sample overshoot on a square wave is about +3 dB, so a signal
 * whose samples top out at -20 dBFS cannot reach 0 dBTP — it reaches -16.9 dBTP.
 * The proof's intent is the gap between the two measurements, hand-computed, so
 * that is what is proved here, with two fixtures instead of one. Reported in the
 * sitting notes rather than quietly satisfied by loosening the assertion.
 */
#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>

#include <cmath>
#include <string>

#include <engine/AudioMeasurements.h>
#include <engine/LoudnessMeter.h>
#include <state/SongCard.h>
#include <ui/MainComponent.h>

#include "TestFixtures.h"

using namespace MusiqueBox;
using Catch::Approx;

namespace {

constexpr double kPi = 3.14159265358979323846;

/// A sine of the given PEAK amplitude, so "-20 dBFS" means peak 0.1 — the
/// convention under which a full-scale sine is 0 dBFS.
juce::AudioBuffer<float> makeSine(int numChannels, double sampleRate, double seconds,
                                  double freqHz, double peakAmplitude) {
    const int n = static_cast<int>(sampleRate * seconds);
    juce::AudioBuffer<float> buf(numChannels, n);
    buf.clear();
    for (int ch = 0; ch < numChannels; ++ch) {
        float* d = buf.getWritePointer(ch);
        for (int i = 0; i < n; ++i) {
            d[i] = static_cast<float>(peakAmplitude * std::sin(2.0 * kPi * freqHz * i / sampleRate));
        }
    }
    return buf;
}

/// A square alternating every two samples: +A, +A, -A, -A, ... i.e. Fs/4.
/// This is the classic inter-sample-peak case — every sample sits at the
/// amplitude, and the band-limited waveform between them overshoots it.
juce::AudioBuffer<float> makeQuarterRateSquare(int numChannels, int numSamples, double amplitude) {
    juce::AudioBuffer<float> buf(numChannels, numSamples);
    for (int ch = 0; ch < numChannels; ++ch) {
        float* d = buf.getWritePointer(ch);
        for (int i = 0; i < numSamples; ++i) {
            d[i] = static_cast<float>(((i % 4) < 2) ? amplitude : -amplitude);
        }
    }
    return buf;
}

/// The measurement with the K-weighting SHELF stage removed, used to show the
/// filter is load-bearing (R27-A: if the stage is gone, the proof must fail).
double integratedWithoutShelf(const juce::AudioBuffer<float>& buffer, double sampleRate) {
    const int numChannels = buffer.getNumChannels();
    const int numSamples = buffer.getNumSamples();
    const int blockLength = static_cast<int>(std::lround(0.4 * sampleRate));
    const int hop = blockLength / 4;

    double bestSum = 0.0;
    int count = 0;
    std::vector<std::vector<double>> weighted;
    for (int ch = 0; ch < numChannels; ++ch) {
        Biquad hp = KWeighting::makeHighPass(sampleRate); // high-pass only, no shelf
        std::vector<double> out(static_cast<std::size_t>(numSamples));
        const float* d = buffer.getReadPointer(ch);
        for (int i = 0; i < numSamples; ++i) {
            out[static_cast<std::size_t>(i)] = hp.process(static_cast<double>(d[i]));
        }
        weighted.push_back(std::move(out));
    }
    for (int start = 0; start + blockLength <= numSamples; start += hop) {
        double power = 0.0;
        for (int ch = 0; ch < numChannels; ++ch) {
            double ss = 0.0;
            for (int i = start; i < start + blockLength; ++i) {
                const double v = weighted[static_cast<std::size_t>(ch)][static_cast<std::size_t>(i)];
                ss += v * v;
            }
            power += ss / blockLength;
        }
        bestSum += power;
        ++count;
    }
    return LoudnessMeter::kOffsetDb + 10.0 * std::log10(bestSum / count);
}

} // namespace

TEST_CASE("R23 s1: K-weighting reproduces the BS.1770-4 coefficient table", "[r23][loudness]") {
    // The standard publishes these at 48 kHz. Tocco derives them from the analog
    // prototype so that 44.1 kHz is right too; this asserts the derivation lands
    // exactly on the published numbers where the published numbers exist.
    const Biquad shelf = KWeighting::makeShelf(48000.0);
    CHECK(shelf.b0 == Approx(1.53512485958697).epsilon(1e-12));
    CHECK(shelf.b1 == Approx(-2.69169618940638).epsilon(1e-12));
    CHECK(shelf.b2 == Approx(1.19839281085285).epsilon(1e-12));
    CHECK(shelf.a1 == Approx(-1.69065929318241).epsilon(1e-12));
    CHECK(shelf.a2 == Approx(0.73248077421585).epsilon(1e-12));

    const Biquad hp = KWeighting::makeHighPass(48000.0);
    CHECK(hp.b0 == Approx(1.0).epsilon(1e-12));
    CHECK(hp.b1 == Approx(-2.0).epsilon(1e-12));
    CHECK(hp.b2 == Approx(1.0).epsilon(1e-12));
    CHECK(hp.a1 == Approx(-1.99004745483398).epsilon(1e-12));
    CHECK(hp.a2 == Approx(0.99007225036621).epsilon(1e-12));
}

TEST_CASE("R23 s1: a 1 kHz sine at -20 dBFS reads -20 LUFS", "[r23][loudness]") {
    // The conformance case. An implementation with the filter or the offset
    // wrong cannot pass this by accident.
    for (double sampleRate : {44100.0, 48000.0}) {
        auto stereo = makeSine(2, sampleRate, 5.0, 1000.0, 0.1);
        LoudnessResult r = LoudnessMeter::measure(stereo, sampleRate);
        REQUIRE(r.measured);
        CHECK(r.integratedLufs == Approx(-20.0).margin(0.1));
        CHECK(r.gatedBlockCount > 0);
    }

    // Same signal, one channel. The standard sums power across channels, so
    // halving the channel count must cost 3 dB. A measurement that ignored the
    // sum would report -20 here as well and this is what catches it.
    auto mono = makeSine(1, 48000.0, 5.0, 1000.0, 0.1);
    LoudnessResult rm = LoudnessMeter::measure(mono, 48000.0);
    REQUIRE(rm.measured);
    CHECK(rm.integratedLufs == Approx(-23.0).margin(0.1));
}

TEST_CASE("R23 s1: the K-weighting stage is load-bearing (R27-A)", "[r23][loudness]") {
    // Remove the shelving filter and the conformance figure must go wrong. If
    // this assertion ever fails it means the 1 kHz test above would pass with
    // the K-weighting deleted, and therefore proves nothing about K-weighting.
    auto stereo = makeSine(2, 48000.0, 5.0, 1000.0, 0.1);
    const double withoutShelf = integratedWithoutShelf(stereo, 48000.0);
    CHECK(std::abs(withoutShelf - (-20.0)) > 0.1);

    LoudnessResult r = LoudnessMeter::measure(stereo, 48000.0);
    REQUIRE(r.measured);
    CHECK(std::abs(r.integratedLufs - withoutShelf) > 0.1);
}

TEST_CASE("R23 s1: true peak is not sample peak", "[r23][truepeak]") {
    const auto& phases = LoudnessMeter::truePeakPhases();

    // The Annex 2 filter is linear phase: phase 3 is phase 0 reversed and phase
    // 2 is phase 1 reversed. A single mistyped coefficient breaks this.
    for (int k = 0; k < LoudnessMeter::kTruePeakPhaseTaps; ++k) {
        const auto rev = static_cast<std::size_t>(LoudnessMeter::kTruePeakPhaseTaps - 1 - k);
        CHECK(phases[3][static_cast<std::size_t>(k)] == Approx(phases[0][rev]).epsilon(1e-15));
        CHECK(phases[2][static_cast<std::size_t>(k)] == Approx(phases[1][rev]).epsilon(1e-15));
    }

    // Fixture A — full scale. Sample peak 0 dBFS, true peak provably above it.
    //
    // +3.0929 dBTP, not +3.0550. Both figures are real and the difference is
    // worth keeping: +3.0550 is the steady-state overshoot of an endless Fs/4
    // square, while +3.0929 occurs at sample 8, where the buffer's own start —
    // silence stepping straight to full scale — is itself an inter-sample
    // event. A true-peak meter must count that, because a file really does
    // begin that way. Both values were computed in Python straight from the
    // Annex 2 table, independently of this C++.
    auto fullScale = makeQuarterRateSquare(2, 4096, 1.0);
    const double tpFull = LoudnessMeter::truePeakDbTP(fullScale);
    CHECK(tpFull == Approx(3.0929).margin(0.02));   // whole buffer, incl. onset
    CHECK(tpFull > 3.0550);                         // strictly above steady state
    CHECK(tpFull > 0.0);                            // the spec's "above 0 dBFS"

    // Fixture B — the same waveform 20 dB down. Sample peak reads exactly
    // -20 dBFS while true peak reads 3 dB higher: the gap is the whole point.
    auto quiet = makeQuarterRateSquare(2, 4096, 0.1);
    AudioMeasurements m = AudioMeasurementCalculator::compute(quiet, 48000.0);
    CHECK(m.peakDbFS == Approx(-20.0).margin(0.01));      // sample peak
    REQUIRE(m.truePeakMeasured);
    CHECK(m.truePeakDbTP == Approx(-16.9071).margin(0.02)); // hand-computed
    CHECK(m.truePeakDbTP > m.peakDbFS + 2.0);
    CHECK(m.truePeakOversampleFactor == 4);

    // Scaling the signal by 20 dB must move both readings by exactly 20 dB —
    // the measurement is a magnitude, and this catches a stray offset that a
    // single-amplitude fixture would not.
    CHECK(tpFull - m.truePeakDbTP == Approx(20.0).margin(0.01));

    // A buffer far too short to gate still has a true peak. This is what the
    // first run of this test caught: `measure()` returned early on the 400 ms
    // block requirement and dropped the peak with it, so a number that was
    // perfectly measurable went missing because a different one was not.
    auto tiny = makeQuarterRateSquare(2, 64, 1.0);
    LoudnessResult shortResult = LoudnessMeter::measure(tiny, 48000.0);
    CHECK_FALSE(shortResult.measured);          // no integrated loudness
    CHECK(shortResult.truePeakMeasured);        // but a true peak all the same
    CHECK(shortResult.truePeakDbTP > 0.0);
}

TEST_CASE("R23 s1: an unmeasurable loudness is absent, never defaulted", "[r23][loudness]") {
    // Shorter than one 400 ms gating block: integrated loudness is undefined,
    // and the honest answer is to say so.
    auto tooShort = makeSine(2, 48000.0, 0.1, 1000.0, 0.1);
    AudioMeasurements m = AudioMeasurementCalculator::compute(tooShort, 48000.0);
    CHECK_FALSE(m.loudnessMeasured);
    CHECK_FALSE(m.loudnessUnmeasuredReason.empty());

    // The JSON must not carry a number the program did not measure.
    const std::string json = m.toJsonString();
    CHECK(json.find("\"integrated_lufs\"") == std::string::npos);
    CHECK(json.find("integrated_lufs_unmeasured_reason") != std::string::npos);

    // And a measured one must carry its unit and its method.
    auto good = makeSine(2, 48000.0, 5.0, 1000.0, 0.1);
    AudioMeasurements gm = AudioMeasurementCalculator::compute(good, 48000.0);
    REQUIRE(gm.loudnessMeasured);
    const std::string goodJson = gm.toJsonString();
    CHECK(goodJson.find("\"integrated_lufs\"") != std::string::npos);
    CHECK(goodJson.find("LUFS") != std::string::npos);
    CHECK(goodJson.find("ITU-R BS.1770-4 gated") != std::string::npos);
    CHECK(goodJson.find("dBTP") != std::string::npos);
}

TEST_CASE("R23 s1: the song card no longer renames RMS as LUFS", "[r23][songcard]") {
    ProjectState project;
    project.bpm = 120.0;

    // A real measurement: the card may quote it and advise from it.
    auto audio = makeSine(2, 48000.0, 5.0, 1000.0, 0.1);
    AudioMeasurements m = AudioMeasurementCalculator::compute(audio, 48000.0);
    REQUIRE(m.loudnessMeasured);
    SongCard card = SongCard::createFromProject(project, m, "Measured");
    CHECK(card.loudnessMeasured);
    CHECK(card.integratedLufs == Approx(-20.0).margin(0.1));

    // The old code produced LUFS as rmsDbFS + 0.5. For this signal the RMS of a
    // -20 dBFS sine is about -23 dBFS, so the fabricated figure would have been
    // about -22.5. Assert the card is nowhere near it — this is the specific
    // number the deleted line would have produced.
    CHECK(std::abs(card.integratedLufs - (m.rmsDbFS + 0.5f)) > 1.0f);

    // No measurement: no figure and, above all, no advice.
    AudioMeasurements none;
    SongCard blank = SongCard::createFromProject(project, none, "Unmeasured");
    CHECK_FALSE(blank.loudnessMeasured);
    CHECK(blank.loudnessAdvice.find("not measured") != std::string::npos);
    CHECK(blank.loudnessAdvice.find("attenuation recommended") == std::string::npos);
    CHECK(blank.toJsonString().find("\"integrated_lufs\"") == std::string::npos);

    // The default-constructed card must not look like a master on target.
    SongCard fresh;
    CHECK_FALSE(fresh.loudnessMeasured);
    CHECK(fresh.integratedLufs != Approx(-14.0f));
}

TEST_CASE("R23 s1: the master loudness readout has text", "[r23][gui]") {
    ProjectState project;
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    UndoStack undoStack(10);
    auto mainCompOwner = TestFixtures::makeMainComponent(project, engine, undoStack);
    MainComponent& mainComp = *mainCompOwner;

    juce::Label& label = mainComp.getMasterLoudnessLabelForTest();

    // Before anything has played there is no measurement, and the label must
    // say so rather than show a number. It was blank for its whole life until
    // this milestone, because juce::Label's one-argument constructor sets the
    // component's NAME and nothing ever called setText.
    CHECK(label.getText().isNotEmpty());
    CHECK(label.getText().toStdString() == "not measured");

    // Now drive the REAL engine's audio path, the way the audio device does,
    // and let the readout update itself.
    //
    // This is the assertion that proves the door rather than the wiring
    // diagram. Checking the initial text alone would pass even if setText were
    // deleted, because the label's constructor now supplies "not measured" —
    // so the only honest proof is a state the constructor cannot produce. Half
    // a second of a 1 kHz test tone through processBlock is that state: if the
    // timer's call to updateMasterLoudnessReadout() is removed, or the setText
    // inside it is removed, the label stays on "not measured" and this fails.
    engine.prepareToPlay(48000.0, 512);

    juce::AudioBuffer<float> in(2, 512);
    juce::AudioBuffer<float> out(2, 512);
    juce::MidiBuffer midi;
    auto pump = [&](int blocks) {
        for (int b = 0; b < blocks; ++b) {
            in.clear();
            out.clear();
            engine.processBlock(in, out, midi);
        }
    };

    // (a) STOPPED transport, empty project. This is the state that caught the
    // real bug: the engine's master metering existed twice, and the loudness
    // meter was wired into the playing path only, so this readout stayed on
    // "not measured" forever. A measurement of silence is still a measurement,
    // and "silent" is a string the label's constructor cannot produce — so this
    // fails if finishMasterOutput() stops being called from the stopped path.
    pump(48); // 48 * 512 = ~0.51 s at 48 kHz, several 100 ms sub-blocks
    float engineLufs = 0.0f;
    REQUIRE(engine.getMasterShortTermLufs(engineLufs));
    mainComp.updateMasterLoudnessReadout();
    CHECK(label.getText().toStdString() == "silent");

    // (b) ROLLING transport with the 1 kHz test oscillator, which renders only
    // on the playing path. Now the readout must be an actual number carrying
    // its unit.
    engine.setTestOscillatorFrequency(1000.0f);
    engine.setPlaying(true);
    pump(96); // ~1.0 s, long enough to flush the 3 s window off silence
    engine.setPlaying(false);

    mainComp.updateMasterLoudnessReadout();
    const std::string shown = label.getText().toStdString();
    CHECK(shown != "not measured");
    CHECK(shown != "silent");
    CHECK(shown.find("LUFS-S") != std::string::npos); // the unit is on the label

    // Direct check of the meter itself against the same conformance signal the
    // integrated measurement uses. Short-term is ungated, so a steady 1 kHz
    // stereo sine at -20 dBFS lands on the same -20 the standard fixes.
    ShortTermLoudnessMeter meter;
    meter.prepare(48000.0);
    auto audio = makeSine(2, 48000.0, 4.0, 1000.0, 0.1);
    meter.processBlock(audio, audio.getNumSamples());
    float lufs = 0.0f;
    REQUIRE(meter.getShortTermLufs(lufs));
    CHECK(lufs == Approx(-20.0f).margin(0.5f));

    // Nothing measured yet -> false, so a caller can never print a stale figure.
    ShortTermLoudnessMeter empty;
    empty.prepare(48000.0);
    float unused = 0.0f;
    CHECK_FALSE(empty.getShortTermLufs(unused));
}
