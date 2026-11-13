/**
 * RecordingTempo.cpp -- see RecordingTempo.h for what this measures and why.
 *
 * The pieces, in the order they run: `toAnalysisRate` (about 22 kHz mono, as Claude2 used),
 * `onsetStrength` (spectral flux, with its slow average taken away so only rises remain),
 * `autocorrelate`, `coarseBest` (which spacing repeats most, 60-200 BPM), `preferredOctave`,
 * `refine` (a comb of beats slid over the rises, 0.05 BPM and 5 ms steps), and `minuteReadings`
 * (each minute on its own, for "steady"). All of it is arithmetic on numbers; nothing is guessed
 * from a filename and nothing calls an AI.
 */
#include "RecordingTempo.h"

#include <common/ToccoAudioFormats.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_dsp/juce_dsp.h>

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <numeric>
#include <sstream>

namespace MusiqueBox {
namespace {

constexpr int kFftOrder = 10, kFftSize = 1 << kFftOrder, kHop = 256;
constexpr double kMinBpm = 60, kMaxBpm = 200, kCoarseStep = 0.25;
constexpr double kShortestSec = 8, kLongestSec = 12 * 60;
constexpr double kKnownConfidence = 0.12;
// The summed log-level rise (across 513 bands) that 1% of slices reach. Measured (R38, numpy, same recipe): clicks
// at 132 BPM reach about 1,750; a steady 220 Hz sine about 1.0 (window edges and rounding). 10 sits far from both.
constexpr double kLeastRise = 10.0;   // below this the best spacing hardly stands out: not known

/** Mono at an integer fraction of the rate, near 22 kHz, by averaging (enough for onsets). */
std::vector<float> toAnalysisRate(const std::vector<float>& mono, double rate, double& outRate) {
    const int factor = std::max(1, static_cast<int>(std::lround(rate / 22050.0)));
    outRate = rate / factor;
    std::vector<float> out(mono.size() / static_cast<size_t>(factor));
    for (size_t i = 0; i < out.size(); ++i) {
        float sum = 0;
        for (int k = 0; k < factor; ++k) sum += mono[i * static_cast<size_t>(factor) + static_cast<size_t>(k)];
        out[i] = sum / static_cast<float>(factor);
    }
    return out;
}

/** How much new sound starts in each slice: the summed rise of log loudness per band. */
std::vector<double> rawFlux(const std::vector<float>& x) {
    juce::dsp::FFT fft(kFftOrder);
    juce::dsp::WindowingFunction<float> window(kFftSize, juce::dsp::WindowingFunction<float>::hann, false);
    std::vector<float> buffer(kFftSize * 2), previous(kFftSize / 2 + 1, 0.0f);
    std::vector<double> flux;
    for (size_t start = 0; start + kFftSize <= x.size(); start += kHop) {
        std::fill(buffer.begin(), buffer.end(), 0.0f);
        std::copy(x.begin() + static_cast<long>(start), x.begin() + static_cast<long>(start + kFftSize), buffer.begin());
        window.multiplyWithWindowingTable(buffer.data(), kFftSize);
        fft.performFrequencyOnlyForwardTransform(buffer.data());
        double rise = 0;
        for (int b = 0; b <= kFftSize / 2; ++b) {
            // log(1 + 100 * level): loud and quiet bands both count, without silence's noise dominating.
            const float level = std::log1p(100.0f * buffer[static_cast<size_t>(b)]);
            rise += std::max(0.0f, level - previous[static_cast<size_t>(b)]);
            previous[static_cast<size_t>(b)] = level;
        }
        flux.push_back(rise);
    }
    return flux;
}

/** Only the rises that stand above their neighbourhood: the flux less its 32-slice average, never below 0. */
std::vector<double> onsetStrength(const std::vector<double>& flux) {
    std::vector<double> out(flux.size());
    std::vector<double> prefix(flux.size() + 1, 0.0);
    for (size_t i = 0; i < flux.size(); ++i) prefix[i + 1] = prefix[i] + flux[i];
    for (size_t i = 0; i < flux.size(); ++i) {
        const size_t lo = i >= 16 ? i - 16 : 0, hi = std::min(flux.size(), i + 16);
        out[i] = std::max(0.0, flux[i] - (prefix[hi] - prefix[lo]) / static_cast<double>(hi - lo));
    }
    return out;
}

/** How alike the onsets are to themselves `lag` slices later, for every lag up to maxLag. */
std::vector<double> autocorrelate(const std::vector<double>& s, size_t from, size_t to, size_t maxLag) {
    std::vector<double> ac(maxLag + 1, 0.0);
    for (size_t lag = 1; lag <= maxLag; ++lag)
        for (size_t i = from; i + lag < to; ++i) ac[lag] += s[i] * s[i + lag];
    return ac;
}

/** The autocorrelation at a fractional lag, read between its two neighbours. */
double acAt(const std::vector<double>& ac, double lag) {
    const auto i = static_cast<size_t>(lag);
    if (i + 1 >= ac.size()) return 0;
    const double f = lag - static_cast<double>(i);
    return ac[i] * (1 - f) + ac[i + 1] * f;
}

/** A tempo's score: the onsets repeat one, two and four beats apart. */
double tempoScore(const std::vector<double>& ac, double bpm, double fps) {
    const double lag = 60.0 / bpm * fps;
    return acAt(ac, lag) + acAt(ac, 2 * lag) + acAt(ac, 4 * lag);
}

struct Coarse { double bpm = 0, score = 0, confidence = 0; std::vector<std::pair<double, double>> all; };

/** Every tempo from 60 to 200 in quarter steps; the best, and how far it stands out from the typical one. */
Coarse coarseBest(const std::vector<double>& ac, double fps, double lo = kMinBpm, double hi = kMaxBpm) {
    Coarse c;
    std::vector<double> scores;
    for (double bpm = lo; bpm <= hi + 1e-9; bpm += kCoarseStep) {
        const double s = tempoScore(ac, bpm, fps);
        c.all.push_back({bpm, s}); scores.push_back(s);
        if (s > c.score) { c.score = s; c.bpm = bpm; }
    }
    if (scores.empty() || c.score <= 0) return c;
    std::nth_element(scores.begin(), scores.begin() + static_cast<long>(scores.size() / 2), scores.end());
    const double median = scores[scores.size() / 2];
    c.confidence = std::clamp((c.score - median) / c.score, 0.0, 1.0);
    return c;
}

/** The score of the tempo nearest `bpm` in the coarse list (0 when outside it). */
double scoreNear(const Coarse& c, double bpm) {
    double best = 0, gap = 1e9;
    for (const auto& [b, s] : c.all) if (std::abs(b - bpm) < gap) { gap = std::abs(b - bpm); best = s; }
    return gap <= 1.0 ? best : 0;
}

/** Half and double tempo look alike: prefer 70-180, and name the other when it scores within 80%. */
double preferredOctave(const Coarse& c, double& other) {
    double bpm = c.bpm;
    while (bpm < 70 && bpm * 2 <= kMaxBpm) bpm *= 2;
    while (bpm > 180 && bpm / 2 >= kMinBpm) bpm /= 2;
    other = 0;
    for (const double alt : {bpm / 2, bpm * 2})
        if (alt >= kMinBpm && alt <= kMaxBpm && scoreNear(c, alt) >= 0.8 * scoreNear(c, bpm)) other = alt;
    return bpm;
}

/** How much onset lies on a comb of beats at this tempo and phase (each tooth a 25 ms bell). */
double combScore(const std::vector<double>& s, double fps, double bpm, double phaseSec) {
    const double period = 60.0 / bpm, sigma = 0.025;
    double total = 0;
    for (double t = phaseSec; t * fps + 3 < static_cast<double>(s.size()); t += period) {
        const int centre = static_cast<int>(std::lround(t * fps)), reach = static_cast<int>(std::ceil(2 * sigma * fps));
        for (int k = std::max(0, centre - reach); k <= centre + reach && k < static_cast<int>(s.size()); ++k) {
            const double d = k / fps - t;
            total += s[static_cast<size_t>(k)] * std::exp(-d * d / (2 * sigma * sigma));
        }
    }
    return total;
}

/** The tempo sharpened to 0.05 BPM within 1.5 BPM of the coarse answer, and where a beat falls. */
void refine(const std::vector<double>& s, double fps, double& bpm, double& phase, double halfRange = 1.5, double step = 0.05) {
    double best = -1, bestBpm = bpm, bestPhase = 0;
    for (double b = bpm - halfRange; b <= bpm + halfRange + 1e-9; b += step)
        for (double p = 0; p < 60.0 / b; p += 0.005) {
            const double score = combScore(s, fps, b, p);
            if (score > best) { best = score; bestBpm = b; bestPhase = p; }
        }
    bpm = std::round(bestBpm * 20) / 20;
    phase = bestPhase;
}

/**
 * Each whole minute read on its own with the same fine comb as the whole song, within 4% of it.
 * R38: the coarse spacing reading per minute wandered 131.6 to 137.1 on a real vocal whose whole reading was 134.9;
 * a voice alone gives a minute too few rises for the coarse method, so "steady" was judged on noise.
 */
std::vector<double> minuteReadings(const std::vector<double>& s, double fps, double bpm) {
    std::vector<double> out;
    const auto minute = static_cast<size_t>(60 * fps);
    for (size_t from = 0; from + minute / 3 <= s.size(); from += minute) {
        const std::vector<double> piece(s.begin() + static_cast<long>(from), s.begin() + static_cast<long>(std::min(s.size(), from + minute)));
        double reading = bpm, phase = 0;
        refine(piece, fps, reading, phase, 0.04 * bpm, 0.1);
        out.push_back(reading);
    }
    return out;
}

/** The rise that 1% of slices reach: how strongly new sounds start in this recording. */
double strongestRise(std::vector<double> flux) {
    if (flux.empty()) return 0;
    std::nth_element(flux.begin(), flux.begin() + static_cast<long>(flux.size() * 99 / 100), flux.end());
    return flux[flux.size() * 99 / 100];
}

/** How many distinct rises stand out: local peaks above a quarter of the strongest 1% of slices. */
size_t countOnsets(const std::vector<double>& s) {
    if (s.size() < 3) return 0;
    std::vector<double> sorted = s;
    std::nth_element(sorted.begin(), sorted.begin() + static_cast<long>(sorted.size() * 99 / 100), sorted.end());
    const double floor = 0.25 * sorted[sorted.size() * 99 / 100];
    if (floor <= 0) return 0;
    size_t count = 0;
    for (size_t i = 1; i + 1 < s.size(); ++i) if (s[i] > floor && s[i] >= s[i - 1] && s[i] > s[i + 1]) ++count;
    return count;
}

/** "132.0" */
std::string bpmText(double bpm) {
    std::ostringstream out;
    out << std::fixed << std::setprecision(1) << bpm;
    return out.str();
}

} // namespace

TempoReading measureRecordingTempo(const std::vector<float>& mono, double sampleRate) {
    TempoReading r;
    if (sampleRate <= 0 || mono.size() < static_cast<size_t>(kShortestSec * sampleRate)) {
        r.why = "the recording is shorter than 8 seconds, too few beats to count"; return r;
    }
    double rate = 0;
    auto x = toAnalysisRate(mono, sampleRate, rate);
    if (x.size() > static_cast<size_t>(kLongestSec * rate)) x.resize(static_cast<size_t>(kLongestSec * rate));
    const auto flux = rawFlux(x);
    if (strongestRise(flux) < kLeastRise) {
        // A held tone or a drone: its slices differ only by rounding, and that noise has a "spacing" too.
        r.why = "nothing starts in it strongly enough to count (a held tone, a drone, or near silence)"; return r;
    }
    const auto s = onsetStrength(flux);
    const double fps = rate / kHop;
    const auto maxLag = static_cast<size_t>(4 * 60.0 / kMinBpm * fps) + 2;
    const auto coarse = coarseBest(autocorrelate(s, 0, s.size(), maxLag), fps);
    r.confidence = coarse.confidence;
    if (coarse.score <= 0 || coarse.confidence < kKnownConfidence) {
        r.why = "no beat spacing stands out from the others (the sound may be free-time, or too even to count)"; return r;
    }
    if (countOnsets(s) < static_cast<size_t>(static_cast<double>(x.size()) / rate / 4.0)) {
        // A held tone, a drone or one hit: too few rises to be a beat (the planted held tone read "known" without this).
        r.why = "too few notes or hits start in it to count a beat"; return r;
    }
    r.bpm = preferredOctave(coarse, r.otherBpm);
    refine(s, fps, r.bpm, r.firstBeatSec);
    // Slice k covers samples k*hop .. k*hop+1024, and a new sound shows in it once the sound is inside the
    // window; timing each slice by its start put every measured beat about 35 ms early (planted 0.33 s read
    // 0.30 s). Its centre is where it is heard.
    r.firstBeatSec = std::fmod(r.firstBeatSec + (kFftSize / 2.0) / rate, 60.0 / r.bpm);
    r.perMinuteBpm = minuteReadings(s, fps, r.bpm);
    // Steady needs evidence: at least two minutes that each agree (review, 2026-11-11: an empty list made all_of
    // true, so a 10 s clip was "steady" and the person was asked to retempo the song on nothing).
    r.steady = r.perMinuteBpm.size() >= 2 && std::all_of(r.perMinuteBpm.begin(), r.perMinuteBpm.end(),
                           [&](double m) { return std::abs(m - r.bpm) <= 0.015 * r.bpm; });
    r.known = true;
    return r;
}

TempoReading measureFileTempo(const std::string& path) {
    TempoReading r;
    try {
        juce::AudioFormatManager formats; registerToccoFormats(formats);
        std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(juce::File(path)));
        if (!reader || reader->sampleRate <= 0) { r.why = "the file could not be read"; return r; }
        const auto frames = static_cast<int>(std::min<juce::int64>(reader->lengthInSamples,
                                                                   static_cast<juce::int64>(kLongestSec * reader->sampleRate)));
        juce::AudioBuffer<float> audio(static_cast<int>(reader->numChannels), frames);
        reader->read(&audio, 0, frames, 0, true, true);
        std::vector<float> mono(static_cast<size_t>(frames), 0.0f);
        for (int ch = 0; ch < audio.getNumChannels(); ++ch)
            for (int i = 0; i < frames; ++i) mono[static_cast<size_t>(i)] += audio.getSample(ch, i) / audio.getNumChannels();
        return measureRecordingTempo(mono, reader->sampleRate);
    } catch (const std::exception& e) { r.why = std::string("the file could not be read (") + e.what() + ")"; }
    return r;
}

std::string tempoReadingSentence(const TempoReading& r) {
    if (!r.known) return "Tocco could not measure a steady tempo in this recording: " + r.why + ".";
    std::ostringstream out;
    out << "Tocco measured this recording at about " << bpmText(r.bpm) << " BPM";
    if (r.steady) out << ", steady";
    else if (r.perMinuteBpm.size() < 2) out << " (too short to tell whether it stays steady)";
    else out << ", NOT steady";
    if (r.perMinuteBpm.size() > 1) {
        out << " (minute by minute:";
        for (size_t i = 0; i < r.perMinuteBpm.size(); ++i) out << (i ? ", " : " ") << bpmText(r.perMinuteBpm[i]);
        out << ")";
    }
    out << ", with a beat at " << std::fixed << std::setprecision(2) << r.firstBeatSec << " s.";
    if (r.otherBpm > 0)
        out << " It reads almost as well at " << bpmText(r.otherBpm) << " BPM (" << (r.otherBpm < r.bpm ? "half" : "double")
            << " time); which one is felt is the person's call.";
    return out.str();
}

} // namespace MusiqueBox
