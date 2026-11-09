#include "engine/LoopContentDetector.h"
#include <common/ToccoAudioFormats.h>   // R37 N35: mp3 without its lead-in

#include <algorithm>
#include <cmath>
#include <complex>
#include <numeric>

#include <juce_audio_formats/juce_audio_formats.h>

namespace MusiqueBox {

namespace {

constexpr double kPi = 3.14159265358979323846;

/** Median of a copy. Empty in, NaN out -- never a silent zero, which would read as
    a real measurement of a signal that was never measured. */
double medianOf(std::vector<double> values) {
    if (values.empty())
        return std::numeric_limits<double>::quiet_NaN();
    std::sort(values.begin(), values.end());
    const size_t middle = values.size() / 2;
    if (values.size() % 2 == 1)
        return values[middle];
    return 0.5 * (values[middle - 1] + values[middle]);
}

/**
 * Iterative radix-2 complex FFT in DOUBLE precision.
 *
 * Hand-rolled rather than taken from juce::dsp::FFT because that one is float, and
 * the quantities this file exists to measure live 100 to 140 dB below the peak --
 * inside single precision's own round-off. A float transform would have measured
 * its own noise floor and called it the recording's. The counterpart in
 * tools/loop_analysis.py is numpy's double-precision rfft, and the two are required
 * to agree by tests/unit/test_f31c_sitting1_detector.cpp; that agreement is only
 * possible if both are double.
 */
void fftInPlace(std::vector<std::complex<double>>& data) {
    const size_t n = data.size();
    for (size_t i = 1, j = 0; i < n; ++i) {
        size_t bit = n >> 1;
        for (; j & bit; bit >>= 1)
            j ^= bit;
        j ^= bit;
        if (i < j)
            std::swap(data[i], data[j]);
    }
    for (size_t len = 2; len <= n; len <<= 1) {
        const double angle = -2.0 * kPi / static_cast<double>(len);
        const std::complex<double> step(std::cos(angle), std::sin(angle));
        for (size_t i = 0; i < n; i += len) {
            std::complex<double> w(1.0, 0.0);
            for (size_t k = 0; k < len / 2; ++k) {
                const std::complex<double> u = data[i + k];
                const std::complex<double> v = data[i + k + len / 2] * w;
                data[i + k] = u + v;
                data[i + k + len / 2] = u - v;
                w *= step;
            }
        }
    }
}

/** Power spectrum of one windowed frame, bins 0 .. size/2 inclusive. */
std::vector<double> powerSpectrum(const std::vector<double>& frame) {
    std::vector<std::complex<double>> buffer(frame.size());
    for (size_t i = 0; i < frame.size(); ++i)
        buffer[i] = std::complex<double>(frame[i], 0.0);
    fftInPlace(buffer);

    std::vector<double> power(frame.size() / 2 + 1);
    for (size_t i = 0; i < power.size(); ++i)
        power[i] = std::norm(buffer[i]);
    return power;
}

/** numpy.hanning: symmetric, denominator N-1. Matching it exactly matters, because
    a periodic window and a symmetric one put the sidelobes in different places and
    the two implementations would then disagree about where a partial's skirt is. */
std::vector<double> hanningWindow(int size) {
    std::vector<double> window(static_cast<size_t>(size));
    if (size == 1) {
        window[0] = 1.0;
        return window;
    }
    for (int i = 0; i < size; ++i)
        window[static_cast<size_t>(i)] =
            0.5 - 0.5 * std::cos(2.0 * kPi * i / static_cast<double>(size - 1));
    return window;
}

/** Local maxima no more than floorDb below the loudest bin. */
std::vector<int> peakBins(const std::vector<double>& power, double floorDb) {
    std::vector<int> peaks;
    if (power.size() < 3)
        return peaks;
    const double loudest = *std::max_element(power.begin(), power.end());
    const double cutoff = loudest * std::pow(10.0, floorDb / 10.0);
    for (size_t i = 1; i + 1 < power.size(); ++i)
        if (power[i] > power[i - 1] && power[i] > power[i + 1] && power[i] >= cutoff)
            peaks.push_back(static_cast<int>(i));
    return peaks;
}

/** Sub-bin peak frequency by parabolic interpolation on the log magnitude. Without
    it a partial is located to half a bin -- 9 cents at 250 Hz with a 16384-point
    frame, which is the same size as the effect being measured. */
double refinePeakHz(const std::vector<double>& power, int index, double binHz) {
    if (index <= 0 || index + 1 >= static_cast<int>(power.size()))
        return index * binHz;
    const double a = std::log(std::max(power[static_cast<size_t>(index - 1)], 1e-30));
    const double b = std::log(std::max(power[static_cast<size_t>(index)], 1e-30));
    const double c = std::log(std::max(power[static_cast<size_t>(index + 1)], 1e-30));
    const double denominator = a - 2.0 * b + c;
    if (std::abs(denominator) < 1e-30)
        return index * binHz;
    const double offset = 0.5 * (a - c) / denominator;
    if (offset <= -1.0 || offset >= 1.0)
        return index * binHz;
    return (index + offset) * binHz;
}

/** The strongest peaks, sorted loudest first, capped at `limit`. */
std::vector<int> strongestPeaks(const std::vector<double>& power, double floorDb, int limit) {
    std::vector<int> peaks = peakBins(power, floorDb);
    std::sort(peaks.begin(), peaks.end(),
              [&power](int a, int b) { return power[static_cast<size_t>(a)] > power[static_cast<size_t>(b)]; });
    if (static_cast<int>(peaks.size()) > limit)
        peaks.resize(static_cast<size_t>(limit));
    return peaks;
}

double bandMedianDb(const std::vector<double>& normalised, double binHz,
                    double lowHz, double highHz) {
    std::vector<double> band;
    for (size_t i = 0; i < normalised.size(); ++i) {
        const double hz = i * binHz;
        if (hz >= lowHz && hz < highHz)
            band.push_back(normalised[i]);
    }
    if (band.empty())
        return std::numeric_limits<double>::quiet_NaN();
    return 10.0 * std::log10(std::max(medianOf(std::move(band)), 1e-30));
}

bool isNaN(double value) { return value != value; }

} // namespace

// --- thresholds ---------------------------------------------------------------

double LoopDetectorThresholds::analysisValue(const std::string& key, double fallback) const {
    const auto found = analysis.find(key);
    return found == analysis.end() ? fallback : found->second;
}

juce::File LoopContentDetector::assetsDirectory() {
    const juce::String marker("loop_detector_thresholds.json");
    for (juce::File start : {juce::File::getCurrentWorkingDirectory(),
                             juce::File::getSpecialLocation(juce::File::currentExecutableFile)
                                 .getParentDirectory()}) {
        juce::File dir = start;
        for (int hop = 0; hop < 5 && dir.exists(); ++hop) {
            const juce::File candidate = dir.getChildFile("assets");
            if (candidate.getChildFile(marker).existsAsFile())
                return candidate;
            dir = dir.getParentDirectory();
        }
    }
    return juce::File::getCurrentWorkingDirectory().getChildFile("assets");
}

LoopDetectorThresholds LoopContentDetector::loadThresholds() {
    return loadThresholds(assetsDirectory().getChildFile("loop_detector_thresholds.json"));
}

LoopDetectorThresholds LoopContentDetector::loadThresholds(const juce::File& file) {
    LoopDetectorThresholds thresholds;
    if (!file.existsAsFile()) {
        thresholds.failureReason =
            "the detector thresholds are missing: " + file.getFullPathName().toStdString();
        return thresholds;
    }

    const juce::var parsed = juce::JSON::parse(file);
    auto* root = parsed.getDynamicObject();
    if (root == nullptr) {
        thresholds.failureReason =
            "the detector thresholds are not a JSON object: " + file.getFullPathName().toStdString();
        return thresholds;
    }

    thresholds.version = parsed["version"].toString().toStdString();

    if (auto* axes = parsed["verdict_axes"].getArray())
        for (const juce::var& axis : *axes)
            thresholds.verdictAxes.push_back(axis.toString().toStdString());

    const auto readNumbers = [&parsed](const char* key, std::map<std::string, double>& into) {
        if (auto* object = parsed[key].getDynamicObject())
            for (const auto& property : object->getProperties())
                into[property.name.toString().toStdString()] = static_cast<double>(property.value);
    };
    readNumbers("minimums", thresholds.minimums);
    readNumbers("maximums", thresholds.maximums);
    readNumbers("analysis", thresholds.analysis);

    if (thresholds.verdictAxes.empty()) {
        thresholds.failureReason =
            "the detector thresholds name no verdict axes: " + file.getFullPathName().toStdString();
        return thresholds;
    }
    for (const std::string& axis : thresholds.verdictAxes) {
        if (thresholds.minimums.count(axis) == 0 && thresholds.maximums.count(axis) == 0) {
            thresholds.failureReason = "verdict axis '" + axis + "' has no threshold in " +
                                       file.getFullPathName().toStdString();
            return thresholds;
        }
    }

    thresholds.loaded = true;
    return thresholds;
}

// --- measuring ----------------------------------------------------------------

LoopContentMetrics LoopContentDetector::measure(const juce::File& file,
                                                const LoopDetectorThresholds& thresholds) {
    LoopContentMetrics metrics;

    if (!thresholds.loaded) {
        metrics.unclassifiedReason = thresholds.failureReason;
        return metrics;
    }

    juce::AudioFormatManager formats;
    MusiqueBox::registerToccoFormats(formats);
    std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(file));
    if (reader == nullptr) {
        metrics.unclassifiedReason =
            "unreadable: no audio format reader accepted " + file.getFileName().toStdString();
        return metrics;
    }

    const int channels = static_cast<int>(reader->numChannels);
    const int64_t length = reader->lengthInSamples;
    if (channels < 1 || length <= 0 || reader->sampleRate <= 0.0) {
        metrics.unclassifiedReason = "unreadable: the file declares no samples";
        return metrics;
    }

    juce::AudioBuffer<float> buffer(channels, static_cast<int>(length));
    if (!reader->read(&buffer, 0, static_cast<int>(length), 0, true, true)) {
        metrics.unclassifiedReason = "unreadable: the reader refused the samples";
        return metrics;
    }

    const int sampleRate = static_cast<int>(reader->sampleRate);
    std::vector<double> mono(static_cast<size_t>(length), 0.0);
    for (int channel = 0; channel < channels; ++channel) {
        const float* source = buffer.getReadPointer(channel);
        for (int64_t i = 0; i < length; ++i)
            mono[static_cast<size_t>(i)] += source[i];
    }
    for (double& sample : mono)
        sample /= static_cast<double>(channels);

    metrics.sampleRate = sampleRate;
    metrics.seconds = static_cast<double>(length) / sampleRate;

    const double minSeconds = thresholds.analysisValue("min_seconds", 0.5);
    if (metrics.seconds < minSeconds) {
        metrics.unclassifiedReason = "too short to window: " +
                                     juce::String(metrics.seconds, 3).toStdString() + "s";
        return metrics;
    }

    double peak = 0.0;
    for (double sample : mono)
        peak = std::max(peak, std::abs(sample));
    metrics.peak = peak;
    if (peak < thresholds.analysisValue("silence_peak", 1e-4)) {
        metrics.unclassifiedReason = "silent: peak " + juce::String(peak, 8).toStdString();
        return metrics;
    }

    const int frameSize = static_cast<int>(thresholds.analysisValue("frame_size", 16384));
    const int hopSize = static_cast<int>(thresholds.analysisValue("hop_size", 8192));
    if (static_cast<int64_t>(mono.size()) < frameSize) {
        metrics.unclassifiedReason = "too short to window: fewer samples than one frame";
        return metrics;
    }

    const std::vector<double> window = hanningWindow(frameSize);
    const double binHz = static_cast<double>(sampleRate) / frameSize;
    const double bandLow = thresholds.analysisValue("band_low_hz", 20.0);
    const double bandHigh = std::min(thresholds.analysisValue("band_high_hz", 16000.0),
                                     sampleRate * 0.45);
    const double powerFloor = thresholds.analysisValue("power_floor", 1e-20);
    const double frameSilence = thresholds.analysisValue("frame_silence_peak", 1e-5);

    int lowBin = std::max(1, static_cast<int>(std::floor(bandLow * frameSize / sampleRate)));
    int highBin = std::min(frameSize / 2,
                           static_cast<int>(std::ceil(bandHigh * frameSize / sampleRate)));

    std::vector<double> flatnessPerFrame;
    std::vector<double> loudestPower;
    double loudestEnergy = -1.0;

    std::vector<double> frame(static_cast<size_t>(frameSize));
    for (size_t start = 0; start + frameSize <= mono.size(); start += static_cast<size_t>(hopSize)) {
        double framePeak = 0.0;
        double energy = 0.0;
        for (int i = 0; i < frameSize; ++i) {
            frame[static_cast<size_t>(i)] = mono[start + static_cast<size_t>(i)] * window[static_cast<size_t>(i)];
            framePeak = std::max(framePeak, std::abs(frame[static_cast<size_t>(i)]));
            energy += frame[static_cast<size_t>(i)] * frame[static_cast<size_t>(i)];
        }
        const std::vector<double> power = powerSpectrum(frame);

        if (energy > loudestEnergy) {
            loudestEnergy = energy;
            loudestPower = power;
        }
        if (framePeak < frameSilence)
            continue;
        if (highBin - lowBin >= 8) {
            double logSum = 0.0;
            double linearSum = 0.0;
            for (int bin = lowBin; bin < highBin; ++bin) {
                const double value = power[static_cast<size_t>(bin)] + powerFloor;
                logSum += std::log(value);
                linearSum += value;
            }
            const int count = highBin - lowBin;
            flatnessPerFrame.push_back(std::exp(logSum / count) / (linearSum / count));
        }
    }

    metrics.framesAnalysed = static_cast<int>(flatnessPerFrame.size());
    metrics.spectralFlatness = medianOf(flatnessPerFrame);

    if (loudestPower.empty() || loudestEnergy <= 0.0) {
        metrics.unclassifiedReason = "could not measure: no frame carried any energy";
        return metrics;
    }

    const double partialFloorDb = thresholds.analysisValue("partial_floor_db", -35.0);
    const double peakFloorDb = thresholds.analysisValue("peak_floor_db", -60.0);

    // --- noise fraction (reported): the share of energy off the partial peaks ---
    {
        double total = 0.0;
        for (size_t i = 1; i < loudestPower.size(); ++i)
            total += loudestPower[i];
        const std::vector<int> peaks = peakBins(loudestPower, partialFloorDb);
        if (total <= 0.0) {
            metrics.noiseFraction = std::numeric_limits<double>::quiet_NaN();
        } else if (peaks.empty()) {
            metrics.noiseFraction = 1.0;
        } else {
            const int width = static_cast<int>(thresholds.analysisValue("peak_band_bins", 3));
            std::vector<bool> onPeak(loudestPower.size(), false);
            for (int bin : peaks) {
                const int from = std::max(1, bin - width);
                const int to = std::min(static_cast<int>(loudestPower.size()) - 1, bin + width);
                for (int i = from; i <= to; ++i)
                    onPeak[static_cast<size_t>(i)] = true;
            }
            double harmonic = 0.0;
            for (size_t i = 1; i < loudestPower.size(); ++i)
                if (onPeak[i])
                    harmonic += loudestPower[i];
            metrics.noiseFraction = std::clamp(1.0 - harmonic / total, 0.0, 1.0);
        }
    }

    // --- harmonic prominence (decides) ---
    {
        const int limit = static_cast<int>(thresholds.analysisValue("prominence_partials", 8));
        const std::vector<int> peaks = strongestPeaks(loudestPower, partialFloorDb, limit);
        const int half = std::max(1, static_cast<int>(std::round(
                             thresholds.analysisValue("skirt_half_width_hz", 250.0) / binHz)));
        const int guard = static_cast<int>(thresholds.analysisValue("skirt_guard_bins", 6));
        const int minBins = static_cast<int>(thresholds.analysisValue("skirt_min_bins", 10));

        std::vector<double> values;
        for (int bin : peaks) {
            const int from = std::max(1, bin - half);
            const int to = std::min(static_cast<int>(loudestPower.size()), bin + half + 1);
            std::vector<double> skirt;
            for (int i = from; i < std::max(from, bin - guard); ++i)
                skirt.push_back(loudestPower[static_cast<size_t>(i)]);
            for (int i = std::min(to, bin + guard + 1); i < to; ++i)
                skirt.push_back(loudestPower[static_cast<size_t>(i)]);
            if (static_cast<int>(skirt.size()) < minBins)
                continue;
            const double floorLevel = std::max(medianOf(std::move(skirt)), 1e-30);
            values.push_back(10.0 * std::log10(
                std::max(loudestPower[static_cast<size_t>(bin)], 1e-30) / floorLevel));
        }
        metrics.harmonicProminenceDb = medianOf(values);
    }

    // --- inharmonicity (decides) ---
    {
        const int limit = static_cast<int>(thresholds.analysisValue("max_partials", 12));
        const std::vector<int> peaks = strongestPeaks(loudestPower, partialFloorDb, limit);
        std::vector<double> freqs;
        for (int bin : peaks) {
            const double hz = refinePeakHz(loudestPower, bin, binHz);
            if (hz >= bandLow)
                freqs.push_back(hz);
        }
        const int minPartials = static_cast<int>(thresholds.analysisValue("min_partials", 3));
        if (peaks.empty()) {
            metrics.inharmonicityCents = std::numeric_limits<double>::quiet_NaN();
        } else if (static_cast<int>(freqs.size()) < minPartials) {
            // A lone sinusoid lies exactly on the series it is the whole of. That is
            // 0 cents, and the most synthetic answer there is -- not a failure to
            // measure, which is what returning NaN here would have said about every
            // pure tone this gate exists to catch.
            metrics.inharmonicityCents = 0.0;
        } else {
            const double lowest = *std::min_element(freqs.begin(), freqs.end());
            const int maxHarmonic = static_cast<int>(thresholds.analysisValue("max_harmonic_number", 32));
            const int divisors = static_cast<int>(thresholds.analysisValue("fundamental_search_divisors", 8));
            double best = std::numeric_limits<double>::quiet_NaN();
            for (int divisor = 1; divisor <= divisors; ++divisor) {
                const double f0 = lowest / divisor;
                if (f0 <= 0.0)
                    break;
                double sum = 0.0;
                for (double hz : freqs) {
                    double number = std::round(hz / f0);
                    number = std::clamp(number, 1.0, static_cast<double>(maxHarmonic));
                    const double cents = 1200.0 * std::log2(hz / (number * f0));
                    sum += cents * cents;
                }
                const double score = std::sqrt(sum / freqs.size());
                if (isNaN(best) || score < best)
                    best = score;
            }
            metrics.inharmonicityCents = best;
        }
    }

    // --- high-band roll-off (reported) ---
    {
        const double loudest = *std::max_element(loudestPower.begin(), loudestPower.end());
        std::vector<double> normalised(loudestPower.size());
        for (size_t i = 0; i < loudestPower.size(); ++i)
            normalised[i] = loudestPower[i] / loudest;
        const double nyquistLimit = sampleRate * 0.45;
        const double reference = bandMedianDb(
            normalised, binHz,
            thresholds.analysisValue("rolloff_reference_low_hz", 2000.0),
            std::min(thresholds.analysisValue("rolloff_reference_high_hz", 4000.0), nyquistLimit));
        const double top = bandMedianDb(
            normalised, binHz,
            thresholds.analysisValue("rolloff_top_low_hz", 8000.0),
            std::min(thresholds.analysisValue("rolloff_top_high_hz", 16000.0), nyquistLimit));
        metrics.highBandRolloffDb = (isNaN(reference) || isNaN(top))
                                        ? std::numeric_limits<double>::quiet_NaN()
                                        : reference - top;
    }

    // --- attack time (reported) ---
    {
        const double hopMs = thresholds.analysisValue("envelope_hop_ms", 1.0);
        const int hop = std::max(1, static_cast<int>(std::round(sampleRate * hopMs / 1000.0)));
        const int frames = static_cast<int>(mono.size()) / hop;
        const int minFrames = static_cast<int>(thresholds.analysisValue("min_envelope_frames", 32));
        if (frames < minFrames) {
            metrics.attackMs = std::numeric_limits<double>::quiet_NaN();
        } else {
            std::vector<double> envelope(static_cast<size_t>(frames), 0.0);
            for (int f = 0; f < frames; ++f) {
                double sum = 0.0;
                for (int i = 0; i < hop; ++i) {
                    const double sample = mono[static_cast<size_t>(f) * hop + i];
                    sum += sample * sample;
                }
                envelope[static_cast<size_t>(f)] = std::sqrt(sum / hop);
            }
            double riseMax = 0.0;
            std::vector<double> rise(static_cast<size_t>(frames), 0.0);
            for (int f = 1; f < frames; ++f) {
                rise[static_cast<size_t>(f)] = envelope[static_cast<size_t>(f)] -
                                               envelope[static_cast<size_t>(f - 1)];
                riseMax = std::max(riseMax, rise[static_cast<size_t>(f)]);
            }
            const double threshold = riseMax * thresholds.analysisValue("onset_rise_fraction", 0.25);
            const int spacing = std::max(1, static_cast<int>(std::round(
                                    thresholds.analysisValue("onset_min_spacing_ms", 40.0) / hopMs)));
            const int windowFrames = static_cast<int>(thresholds.analysisValue("attack_window_frames", 120));

            std::vector<double> times;
            if (threshold > 0.0) {
                int last = -spacing;
                for (int f = 1; f < frames; ++f) {
                    if (rise[static_cast<size_t>(f)] < threshold || f - last < spacing)
                        continue;
                    last = f;
                    int begin = f;
                    while (begin > 0 && envelope[static_cast<size_t>(begin - 1)] < envelope[static_cast<size_t>(begin)] &&
                           f - begin < windowFrames)
                        --begin;
                    const int end = std::min(frames, f + windowFrames);
                    if (end - begin < 3)
                        continue;
                    const double base = envelope[static_cast<size_t>(begin)];
                    double localPeak = base;
                    for (int i = begin; i < end; ++i)
                        localPeak = std::max(localPeak, envelope[static_cast<size_t>(i)]);
                    const double span = localPeak - base;
                    if (span <= 0.0)
                        continue;
                    const double low = base + 0.1 * span;
                    const double high = base + 0.9 * span;
                    int lowIndex = -1;
                    int highIndex = -1;
                    for (int i = begin; i < end; ++i) {
                        if (lowIndex < 0 && envelope[static_cast<size_t>(i)] >= low)
                            lowIndex = i;
                        if (highIndex < 0 && envelope[static_cast<size_t>(i)] >= high)
                            highIndex = i;
                    }
                    if (lowIndex < 0 || highIndex < 0 || highIndex < lowIndex)
                        continue;
                    times.push_back((highIndex - lowIndex) * hop * 1000.0 / sampleRate);
                }
            }
            metrics.attackMs = medianOf(times);
        }
    }

    juce::ignoreUnused(peakFloorDb);

    // A quantity that could not be measured is not a zero. Every voting axis must
    // have a number before this file is allowed a verdict.
    for (const std::string& axis : thresholds.verdictAxes) {
        const double value = (axis == "harmonic_prominence_db")   ? metrics.harmonicProminenceDb
                             : (axis == "inharmonicity_cents")    ? metrics.inharmonicityCents
                             : (axis == "spectral_flatness")      ? metrics.spectralFlatness
                             : (axis == "noise_fraction")         ? metrics.noiseFraction
                             : (axis == "attack_ms")              ? metrics.attackMs
                             : (axis == "high_band_rolloff_db")   ? metrics.highBandRolloffDb
                                                                  : std::numeric_limits<double>::quiet_NaN();
        if (isNaN(value)) {
            metrics.unclassifiedReason = "could not measure: " + axis;
            return metrics;
        }
    }

    metrics.classified = true;
    return metrics;
}

// --- classifying --------------------------------------------------------------

std::string toString(LoopVerdict verdict) {
    switch (verdict) {
        case LoopVerdict::Played: return "played";
        case LoopVerdict::Synthesised: return "synthesised";
        case LoopVerdict::Unclassifiable: break;
    }
    return "unclassifiable";
}

LoopContentVerdict LoopContentDetector::classify(const LoopContentMetrics& metrics,
                                                 const LoopDetectorThresholds& thresholds) {
    LoopContentVerdict result;
    result.metrics = metrics;

    if (!thresholds.loaded) {
        result.reason = thresholds.failureReason;
        return result;
    }
    if (!metrics.classified) {
        result.reason = metrics.unclassifiedReason;
        return result;
    }

    const auto valueOf = [&metrics](const std::string& axis) {
        if (axis == "harmonic_prominence_db") return metrics.harmonicProminenceDb;
        if (axis == "inharmonicity_cents") return metrics.inharmonicityCents;
        if (axis == "spectral_flatness") return metrics.spectralFlatness;
        if (axis == "noise_fraction") return metrics.noiseFraction;
        if (axis == "attack_ms") return metrics.attackMs;
        if (axis == "high_band_rolloff_db") return metrics.highBandRolloffDb;
        return std::numeric_limits<double>::quiet_NaN();
    };

    std::vector<std::string> failed;
    for (const std::string& axis : thresholds.verdictAxes) {
        const double value = valueOf(axis);
        const auto minimum = thresholds.minimums.find(axis);
        const bool satisfied = (minimum != thresholds.minimums.end())
                                   ? value >= minimum->second
                                   : value <= thresholds.maximums.at(axis);
        result.axes[axis] = satisfied;
        if (!satisfied)
            failed.push_back(axis);
    }

    // PLAYED requires every axis. A majority vote is defeated by gaming the
    // majority; this asks an adder of noise to defeat all of them at once, and it
    // errs the way a gate should -- the cost of refusing a real recording is a
    // sentence in the notes, the cost of accepting a sine stack is this project's
    // last three rounds.
    result.verdict = failed.empty() ? LoopVerdict::Played : LoopVerdict::Synthesised;

    juce::String sentence;
    sentence << "prominence " << juce::String(metrics.harmonicProminenceDb, 1) << " dB, "
             << "inharmonicity " << juce::String(metrics.inharmonicityCents, 2) << " cents, "
             << "attack " << juce::String(metrics.attackMs, 2) << " ms, "
             << "roll-off " << juce::String(metrics.highBandRolloffDb, 1) << " dB";
    if (!failed.empty()) {
        sentence << " -- fails ";
        for (size_t i = 0; i < failed.size(); ++i)
            sentence << (i ? ", " : "") << juce::String(failed[i]);
    }
    result.reason = sentence.toStdString();
    return result;
}

LoopContentVerdict LoopContentDetector::inspect(const juce::File& file,
                                                const LoopDetectorThresholds& thresholds) {
    return classify(measure(file, thresholds), thresholds);
}

} // namespace MusiqueBox
