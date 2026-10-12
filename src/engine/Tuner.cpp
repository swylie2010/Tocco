/**
 * Tuner.cpp -- the single-frame YIN reading and the audio-thread tap.
 * See Tuner.h for how the pieces fit together.
 */
#include "Tuner.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace MusiqueBox {

namespace {

constexpr float kYinThreshold = 0.15f;        // the paper's usual dip threshold
constexpr float kTunerSignalFloor = 0.00316f; // -50 dBFS, same floor as RecordSetup
constexpr int kTapMaxBlock = 8192;            // largest block the writer may add mid-copy

float windowPeak(const float* x, int n) {
    float peak = 0.0f;
    for (int i = 0; i < n; ++i) peak = std::max(peak, std::abs(x[i]));
    return peak;
}

/** YIN steps 2-3: d'(tau), the cumulative-mean-normalised difference, for
    tau in [0, tauMax]. d'(0) is 1 by definition. */
std::vector<float> normalisedDifference(const float* x, int n, int tauMax) {
    const int span = n - tauMax;   // every lag compares the same number of samples
    std::vector<float> dPrime(static_cast<size_t>(tauMax) + 1, 1.0f);
    double running = 0.0;
    for (int tau = 1; tau <= tauMax; ++tau) {
        double sum = 0.0;
        for (int j = 0; j < span; ++j) {
            const double diff = static_cast<double>(x[j]) - x[j + tau];
            sum += diff * diff;
        }
        running += sum;
        dPrime[static_cast<size_t>(tau)] = running > 0.0 ? static_cast<float>(sum * tau / running) : 1.0f;
    }
    return dPrime;
}

/** YIN step 4: the first dip under the threshold, walked down to its floor.
    -1 when nothing in [tauMin, tauMax] is periodic enough. */
int firstDip(const std::vector<float>& dPrime, int tauMin, int tauMax) {
    for (int tau = tauMin; tau <= tauMax; ++tau) {
        if (dPrime[static_cast<size_t>(tau)] >= kYinThreshold) continue;
        while (tau + 1 <= tauMax && dPrime[static_cast<size_t>(tau) + 1] < dPrime[static_cast<size_t>(tau)]) ++tau;
        return tau;
    }
    return -1;
}

/** YIN step 5: a parabola through the dip and its neighbours puts the true
    period between whole samples. Without it the reading moves in ~17-cent
    steps at A4. */
double refinedPeriod(const std::vector<float>& dPrime, int tau) {
    if (tau <= 0 || tau + 1 >= static_cast<int>(dPrime.size())) return tau;
    const double a = dPrime[static_cast<size_t>(tau) - 1];
    const double b = dPrime[static_cast<size_t>(tau)];
    const double c = dPrime[static_cast<size_t>(tau) + 1];
    const double bend = a - 2.0 * b + c;
    if (std::abs(bend) < 1e-12) return tau;
    return tau + 0.5 * (a - c) / bend;
}

void nameThePitch(TunerReading& r) {
    const double fromA4 = 12.0 * std::log2(r.hz / r.referenceHz);
    r.midiNote = 69 + static_cast<int>(std::lround(fromA4));
    r.cents = 100.0 * (fromA4 - (r.midiNote - 69));
    r.noteName = tunerNoteName(r.midiNote);
}

} // namespace

std::string tunerNoteName(int midiNote) {
    static const char* const names[12] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
    if (midiNote < 0) return {};
    return std::string(names[midiNote % 12]) + std::to_string(midiNote / 12 - 1);
}

TunerReading readTuner(const float* samples, int count, double sampleRate, double referenceHz) {
    TunerReading r;
    r.referenceHz = std::clamp(referenceHz, kTunerMinReferenceHz, kTunerMaxReferenceHz);
    if (samples == nullptr || count <= 0 || sampleRate <= 0.0) return r;
    r.level = windowPeak(samples, count);
    if (r.level < kTunerSignalFloor) return r;   // NoSignal: nothing to name
    r.state = TunerReading::State::NoPitch;
    const int tauMin = std::max(2, static_cast<int>(std::floor(sampleRate / kTunerMaxHz)));
    const int tauMax = std::min(count / 2, static_cast<int>(std::ceil(sampleRate / kTunerMinHz)));
    if (tauMax <= tauMin + 1) return r;
    const auto dPrime = normalisedDifference(samples, count, tauMax);
    const int tau = firstDip(dPrime, tauMin, tauMax);
    if (tau < 0) return r;
    r.confidence = std::clamp(1.0f - dPrime[static_cast<size_t>(tau)], 0.0f, 1.0f);
    r.hz = sampleRate / refinedPeriod(dPrime, tau);
    r.state = TunerReading::State::Pitch;
    nameThePitch(r);
    return r;
}

std::string describeTunerReading(const TunerReading& reading) {
    if (reading.state == TunerReading::State::NoSignal) return "No signal";
    if (reading.state == TunerReading::State::NoPitch) return "No clear pitch";
    if (std::abs(reading.cents) <= kTunerInTuneCents) return "In tune: " + reading.noteName;
    char cents[32];
    std::snprintf(cents, sizeof(cents), "%.1f", std::abs(reading.cents));
    return reading.noteName + ", " + cents + (reading.cents > 0.0 ? " cents sharp" : " cents flat");
}

void TunerTap::write(const float* samples, int count) noexcept {
    uint64_t at = mWritten.load(std::memory_order_relaxed);
    for (int i = 0; i < count; ++i, ++at) {
        mRing[at % kCapacity] = samples[i];
    }
    // Published after the samples: a reader that sees this count sees them.
    mWritten.store(at, std::memory_order_release);
}

bool TunerTap::readNewest(std::vector<float>& out, uint64_t sinceTotal) const {
    const uint64_t end = mWritten.load(std::memory_order_acquire);
    if (end < sinceTotal + kTunerWindow) return false;   // not a full fresh window yet
    out.resize(kTunerWindow);
    const uint64_t first = end - kTunerWindow;
    for (int i = 0; i < kTunerWindow; ++i) out[static_cast<size_t>(i)] = mRing[(first + i) % kCapacity];
    // The writer may have moved on while we copied. If it could have reached
    // the oldest sample we copied (counting a block it has not published yet),
    // the copy may mix two moments: throw it away rather than analyse it.
    const uint64_t after = mWritten.load(std::memory_order_acquire);
    return after + kTapMaxBlock < first + kCapacity;
}

} // namespace MusiqueBox
