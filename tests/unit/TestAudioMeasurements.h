/*
 * TestAudioMeasurements.h
 * =============================================================================
 * Measurements a proof makes on a rendered buffer, written once.
 *
 * WHY THIS FILE EXISTS. computeHarmonicDistortionRatio was a `static` function
 * inside test_f39_sitting2_amp_pedals.cpp, which meant the next proof that
 * needed it had to copy it -- and a measurement that exists twice is a
 * measurement that can disagree with itself, which is exactly the shape this
 * round keeps finding in the code under test. F39c sitting 1 needs the same
 * distortion figure for the saturator, so it moved here.
 *
 * This is NOT TestFixtures.h. That header forward-declares only and must not
 * drag JUCE into every test that includes it; these functions take a
 * juce::AudioBuffer, so they need JUCE and live apart from it.
 *
 * Nothing here allocates a buffer or touches the disk. Every function is a
 * read-only pass over samples the caller already has.
 * =============================================================================
 */

#pragma once

#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_core/juce_core.h>
#include <cmath>
#include <algorithm>

namespace MusiqueBox {
namespace TestMeasure {

/** How much of the signal's energy is NOT at the fundamental, as a ratio in
    [0, 1]. A pure sine reads near zero; anything that bends the waveform reads
    higher. Moved verbatim from test_f39_sitting2_amp_pedals.cpp. */
inline float harmonicDistortionRatio(const juce::AudioBuffer<float>& buffer,
                                     double sampleRate, float fundamentalFreq) {
    int numSamples = buffer.getNumSamples();
    if (numSamples <= 0) return 0.0f;
    const float* samples = buffer.getReadPointer(0);

    double fundCos = 0.0, fundSin = 0.0;
    double totalEnergy = 0.0;

    double w0 = 2.0 * juce::MathConstants<double>::pi * fundamentalFreq / sampleRate;
    for (int i = 0; i < numSamples; ++i) {
        double val = samples[i];
        totalEnergy += val * val;
        fundCos += val * std::cos(w0 * i);
        fundSin += val * std::sin(w0 * i);
    }

    if (totalEnergy <= 1e-9) return 0.0f;

    double fundEnergy = (fundCos * fundCos + fundSin * fundSin) * (2.0 / numSamples);
    double nonFundEnergy = std::max(0.0, totalEnergy - fundEnergy);
    return static_cast<float>(std::sqrt(nonFundEnergy / totalEnergy));
}

/** The loudest sample in the buffer, in dBFS. Silence reads -200. */
inline float peakDb(const juce::AudioBuffer<float>& buffer) {
    float peak = buffer.getMagnitude(0, buffer.getNumSamples());
    if (peak <= 1.0e-10f) return -200.0f;
    return 20.0f * std::log10(peak);
}

/** Root-mean-square level of one channel, in dBFS. Silence reads -200. */
inline float rmsDb(const juce::AudioBuffer<float>& buffer, int channel = 0) {
    if (buffer.getNumSamples() <= 0 || channel >= buffer.getNumChannels()) return -200.0f;
    float rms = buffer.getRMSLevel(channel, 0, buffer.getNumSamples());
    if (rms <= 1.0e-10f) return -200.0f;
    return 20.0f * std::log10(rms);
}

/** The largest absolute difference between two renders, sample for sample.
    Zero means the two are bit-identical over their common length. */
inline float maxAbsDifference(const juce::AudioBuffer<float>& a, const juce::AudioBuffer<float>& b) {
    int channels = std::min(a.getNumChannels(), b.getNumChannels());
    int samples = std::min(a.getNumSamples(), b.getNumSamples());
    float worst = 0.0f;
    for (int ch = 0; ch < channels; ++ch) {
        const float* pa = a.getReadPointer(ch);
        const float* pb = b.getReadPointer(ch);
        for (int i = 0; i < samples; ++i) {
            worst = std::max(worst, std::abs(pa[i] - pb[i]));
        }
    }
    return worst;
}

/** The biggest jump between one sample and the next, on one channel. A click is
    a step in the waveform, so this is what a click measures as: a 440 Hz sine at
    44.1 kHz steps by at most 0.063 between neighbours, and a shifter that jumps
    its read pointer produces a step many times that. */
inline float maxSampleStep(const juce::AudioBuffer<float>& buffer, int channel = 0) {
    if (buffer.getNumSamples() < 2 || channel >= buffer.getNumChannels()) return 0.0f;
    const float* p = buffer.getReadPointer(channel);
    float worst = 0.0f;
    for (int i = 1; i < buffer.getNumSamples(); ++i) {
        worst = std::max(worst, std::abs(p[i] - p[i - 1]));
    }
    return worst;
}

/** The strongest frequency in the buffer, found by scanning a band with a
    Goertzel-style correlation. `binHz` sets how fine the scan is. */
inline float dominantFrequency(const juce::AudioBuffer<float>& buffer, double sampleRate,
                               float searchLowHz, float searchHighHz, float binHz = 0.5f) {
    int numSamples = buffer.getNumSamples();
    if (numSamples <= 0) return 0.0f;
    const float* samples = buffer.getReadPointer(0);

    float best = searchLowHz;
    double bestEnergy = -1.0;
    for (float f = searchLowHz; f <= searchHighHz; f += binHz) {
        double w = 2.0 * juce::MathConstants<double>::pi * f / sampleRate;
        double re = 0.0, im = 0.0;
        for (int i = 0; i < numSamples; ++i) {
            re += samples[i] * std::cos(w * i);
            im += samples[i] * std::sin(w * i);
        }
        double energy = re * re + im * im;
        if (energy > bestEnergy) {
            bestEnergy = energy;
            best = f;
        }
    }
    return best;
}

/** The tone's frequency measured from how often the waveform crosses zero,
    rather than from which FFT bin is loudest.

    WHY BOTH EXIST. A spectral peak answers "where is the most energy"; a zero
    crossing rate answers "what note is this". They are the same for a clean
    tone and they part company for a tone whose phase wobbles -- which is what
    a two-tap pitch shifter produces, and what F39c sitting 1 measured. Pitch is
    the thing a musician was promised, so pitch is what a pitch shifter is held
    to; the spectral spread is reported separately and not hidden.

    Counts upward crossings only, and ignores the first and last tenth of the
    buffer so that a fade at either edge cannot be counted as a cycle. */
inline float zeroCrossingFrequency(const juce::AudioBuffer<float>& buffer, double sampleRate,
                                   int channel = 0) {
    int n = buffer.getNumSamples();
    if (n < 100 || channel >= buffer.getNumChannels()) return 0.0f;
    int from = n / 10, to = n - n / 10;
    const float* p = buffer.getReadPointer(channel);
    int crossings = 0;
    int firstAt = -1, lastAt = -1;
    for (int i = from + 1; i < to; ++i) {
        if (p[i - 1] <= 0.0f && p[i] > 0.0f) {
            if (firstAt < 0) firstAt = i;
            lastAt = i;
            ++crossings;
        }
    }
    if (crossings < 2 || lastAt <= firstAt) return 0.0f;
    // crossings-1 whole cycles span firstAt..lastAt.
    double seconds = static_cast<double>(lastAt - firstAt) / sampleRate;
    return static_cast<float>((crossings - 1) / seconds);
}

/** The average frequency of a tone, found by demodulating against `centreHz`
    and following the residual phase.

    WHY NOT THE LOUDEST FFT BIN, AND WHY NOT ZERO CROSSINGS. F39c sitting 1
    measured a pitch-shifted tone three ways and got three answers: the loudest
    bin said 676 Hz, the zero crossings said 654.6 Hz, and this said 654.3 Hz.
    The first two are wrong for the same reason -- a grain shifter phase-
    modulates its output, which spreads energy into sidebands that can be
    stronger than the carrier and puts dips in the envelope that upset a
    crossing count. This measures the thing a musician means by pitch: how much
    phase the tone accumulates per second, averaged over the whole buffer.

    The block is 512 samples so that no plausible modulation can complete a
    cycle inside one block, which is what makes the unwrap below safe; the
    reading was checked against block sizes from 256 to 4410 and moved by less
    than a cent. */
inline float meanFrequencyAbout(const juce::AudioBuffer<float>& buffer, double sampleRate,
                                float centreHz, int channel = 0) {
    const int blockSamples = 512;
    int n = buffer.getNumSamples();
    if (n < 4 * blockSamples || channel >= buffer.getNumChannels()) return 0.0f;
    const float* p = buffer.getReadPointer(channel);
    const double w = 2.0 * juce::MathConstants<double>::pi * centreHz / sampleRate;

    double previous = 0.0;
    double totalDrift = 0.0;
    int blocks = 0;
    for (int b = 0; b + blockSamples <= n; b += blockSamples) {
        double re = 0.0, im = 0.0;
        for (int i = b; i < b + blockSamples; ++i) {
            re += p[i] * std::cos(w * i);
            im -= p[i] * std::sin(w * i);
        }
        double phase = std::atan2(im, re);
        if (blocks > 0) {
            double d = phase - previous;
            const double twoPi = 2.0 * juce::MathConstants<double>::pi;
            while (d >  juce::MathConstants<double>::pi) d -= twoPi;
            while (d < -juce::MathConstants<double>::pi) d += twoPi;
            totalDrift += d;
        }
        previous = phase;
        ++blocks;
    }
    if (blocks < 2) return 0.0f;
    double seconds = static_cast<double>(blocks - 1) * blockSamples / sampleRate;
    return static_cast<float>(centreHz + totalDrift / (2.0 * juce::MathConstants<double>::pi * seconds));
}

/** How much of the buffer sits at one exact frequency, as a normalised
    correlation magnitude. Used to say "the note that was there has gone"
    without asking which note replaced it. */
inline float magnitudeAt(const juce::AudioBuffer<float>& buffer, double sampleRate,
                         float frequencyHz, int channel = 0) {
    int n = buffer.getNumSamples();
    if (n <= 0 || channel >= buffer.getNumChannels()) return 0.0f;
    const float* p = buffer.getReadPointer(channel);
    const double w = 2.0 * juce::MathConstants<double>::pi * frequencyHz / sampleRate;
    double re = 0.0, im = 0.0;
    for (int i = 0; i < n; ++i) {
        re += p[i] * std::cos(w * i);
        im -= p[i] * std::sin(w * i);
    }
    return static_cast<float>(std::sqrt(re * re + im * im) / n);
}

/** How far apart two frequencies are, in cents. 100 cents is one semitone. */
inline float centsBetween(float measuredHz, float expectedHz) {
    if (measuredHz <= 0.0f || expectedHz <= 0.0f) return 1.0e6f;
    return 1200.0f * std::log2(measuredHz / expectedHz);
}

} // namespace TestMeasure
} // namespace MusiqueBox
